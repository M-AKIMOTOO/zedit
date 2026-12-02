#import <Cocoa/Cocoa.h>
#include <stdlib.h>
#include "zip.h"
#include "vim_mode.h"
#include "terminal.h"
#include "cli.h"

@interface Zedit : NSObject <NSApplicationDelegate,NSWindowDelegate,NSTableViewDataSource,NSTableViewDelegate,NSTextViewDelegate>
@property(strong) NSWindow *window;
@property(strong) NSTableView *table;
@property(strong) NSTextView *editor;
@property(strong) NSTextField *status;
@property(strong) NSButton *saveButton;
@property(strong) NSButton *saveAsButton;
@property ze_archive *archive;
@property NSInteger active;
@property BOOL loading;
@property BOOL bufferDirty;
@property BOOL leaving;
@end
@implementation Zedit
- (void)report:(const char *)message {
    NSAlert *alert=[NSAlert new];alert.messageText=@"zedit";
    alert.informativeText=[NSString stringWithUTF8String:message] ?: @"Unknown error.";
    alert.alertStyle=NSAlertStyleWarning;[alert runModal];
}
- (void)updateTitle {
    NSString *name=self.archive?[[NSString stringWithUTF8String:self.archive->path] lastPathComponent]:@"ZIP text editor";
    self.window.title=[name stringByAppendingString:@" — zedit"];
    self.window.documentEdited=self.bufferDirty||ze_dirty(self.archive);
    self.saveButton.enabled=self.archive!=NULL;self.saveAsButton.enabled=self.archive!=NULL;
}
- (BOOL)commit {
    if(!self.archive||self.active<0||!self.bufferDirty)return YES;
    char error[256];
    if(!ze_set_text(self.archive,(size_t)self.active,self.editor.string.UTF8String,error,sizeof(error))) {
        [self report:error];return NO;
    }
    self.bufferDirty=NO;
    [self.table reloadDataForRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)self.active]
                          columnIndexes:[NSIndexSet indexSetWithIndex:0]];
    [self updateTitle];return YES;
}
- (BOOL)saveZipAs:(BOOL)as {
    if(!self.archive||![self commit])return NO;
    NSString *path=[NSString stringWithUTF8String:self.archive->path];
    if(as) {
        NSSavePanel *panel=[NSSavePanel savePanel];panel.title=@"Save ZIP as";
        panel.nameFieldStringValue=path.lastPathComponent;
        panel.directoryURL=[NSURL fileURLWithPath:path.stringByDeletingLastPathComponent];
        if([panel runModal]!=NSModalResponseOK)return NO;
        path=panel.URL.path;
    }
    char error[256];
    if(!ze_save(self.archive,path.UTF8String,error,sizeof(error))) {[self report:error];return NO;}
    self.bufferDirty=NO;[self.table reloadData];[self updateTitle];return YES;
}
- (BOOL)canLeave {
    if(!self.bufferDirty&&!ze_dirty(self.archive))return YES;
    NSAlert *alert=[NSAlert new];alert.messageText=@"Save changes to the ZIP?";
    [alert addButtonWithTitle:@"Save"];[alert addButtonWithTitle:@"Discard"];[alert addButtonWithTitle:@"Cancel"];
    NSModalResponse answer=[alert runModal];
    return answer==NSAlertSecondButtonReturn||(answer==NSAlertFirstButtonReturn&&[self saveZipAs:NO]);
}
- (void)openPath:(NSString *)path {
    if(![self canLeave])return;
    char error[256];ze_archive *next=ze_open(path.UTF8String,error,sizeof(error));
    if(!next){[self report:error];return;}
    self.loading=YES;ze_close(self.archive);self.archive=next;self.active=-1;self.bufferDirty=NO;
    self.editor.string=@"";self.editor.editable=NO;[self.editor.undoManager removeAllActions];
    [self.table deselectAll:nil];[self.table reloadData];self.loading=NO;[self updateTitle];
    self.status.stringValue=@"Choose an entry. UTF-8 text, up to 32 MiB per entry.";
    for(size_t i=0;i<next->count;i++)if(!next->entries[i].directory) {
        [self.table selectRowIndexes:[NSIndexSet indexSetWithIndex:i] byExtendingSelection:NO];break;
    }
}
- (void)openDocument:(id)sender {
    (void)sender;NSOpenPanel *panel=[NSOpenPanel openPanel];panel.title=@"Open ZIP";
    panel.allowsMultipleSelection=NO;panel.canChooseDirectories=NO;
    if([panel runModal]==NSModalResponseOK)[self openPath:panel.URL.path];
}
- (void)saveDocument:(id)sender {(void)sender;[self saveZipAs:NO];}
- (void)saveDocumentAs:(id)sender {(void)sender;[self saveZipAs:YES];}
- (NSInteger)numberOfRowsInTableView:(NSTableView *)table {(void)table;return self.archive?(NSInteger)self.archive->count:0;}
- (id)tableView:(NSTableView *)table objectValueForTableColumn:(NSTableColumn *)column row:(NSInteger)row {
    (void)table;(void)column;ze_entry *f=&self.archive->entries[row];
    NSString *name=[NSString stringWithUTF8String:f->name];
    return f->dirty?[@"● " stringByAppendingString:name]:name;
}
- (void)tableViewSelectionDidChange:(NSNotification *)notification {
    (void)notification;if(self.loading)return;
    NSInteger index=self.table.selectedRow,old=self.active;
    if(![self commit]) {
        self.loading=YES;
        if(old>=0)[self.table selectRowIndexes:[NSIndexSet indexSetWithIndex:(NSUInteger)old] byExtendingSelection:NO];
        else [self.table deselectAll:nil];
        self.loading=NO;return;
    }
    self.loading=YES;self.active=-1;char error[256],*text=NULL;
    if(self.archive&&index>=0)text=ze_text(self.archive,(size_t)index,error,sizeof(error));
    if(text) {
        self.editor.string=[NSString stringWithUTF8String:text];free(text);self.active=index;
        ze_entry *f=&self.archive->entries[index];
        self.status.stringValue=[NSString stringWithFormat:@"%s  ·  UTF-8%s  ·  %s",f->name,f->bom?" BOM":"",f->newline==1?"CRLF":f->newline==2?"CR":"LF"];
    } else {
        self.editor.string=@"";
        self.status.stringValue=index>=0?[NSString stringWithUTF8String:error]:@"Open a ZIP and choose a text file.";
    }
    [self.editor.undoManager removeAllActions];self.editor.editable=self.active>=0;
    self.bufferDirty=NO;self.loading=NO;[self updateTitle];
}
- (void)textDidChange:(NSNotification *)notification {
    (void)notification;if(!self.loading&&self.active>=0&&!self.bufferDirty){self.bufferDirty=YES;[self updateTitle];}
}
- (BOOL)windowShouldClose:(NSWindow *)window {
    (void)window;BOOL ok=[self canLeave];if(ok)self.leaving=YES;return ok;
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app {
    (void)app;return self.leaving||[self canLeave]?NSTerminateNow:NSTerminateCancel;
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {(void)app;return YES;}
- (BOOL)application:(NSApplication *)app openFile:(NSString *)path {(void)app;[self openPath:path];return YES;}
- (NSMenuItem *)item:(NSMenu *)menu title:(NSString *)title action:(SEL)action key:(NSString *)key {
    NSMenuItem *item=[[NSMenuItem alloc] initWithTitle:title action:action keyEquivalent:key];
    [menu addItem:item];return item;
}
- (void)menus {
    NSMenu *bar=[NSMenu new];NSApp.mainMenu=bar;
    NSMenuItem *appItem=[NSMenuItem new];[bar addItem:appItem];NSMenu *app=[NSMenu new];appItem.submenu=app;
    [self item:app title:@"Quit zedit" action:@selector(terminate:) key:@"q"];
    NSMenuItem *fileItem=[NSMenuItem new];fileItem.title=@"File";[bar addItem:fileItem];
    NSMenu *file=[[NSMenu alloc] initWithTitle:@"File"];fileItem.submenu=file;
    [self item:file title:@"Open ZIP…" action:@selector(openDocument:) key:@"o"];
    [self item:file title:@"Save" action:@selector(saveDocument:) key:@"s"];
    NSMenuItem *saveAs=[self item:file title:@"Save As…" action:@selector(saveDocumentAs:) key:@"S"];
    saveAs.keyEquivalentModifierMask=NSEventModifierFlagCommand|NSEventModifierFlagShift;
    NSMenuItem *editItem=[NSMenuItem new];editItem.title=@"Edit";[bar addItem:editItem];
    NSMenu *edit=[[NSMenu alloc] initWithTitle:@"Edit"];editItem.submenu=edit;
    [self item:edit title:@"Undo" action:@selector(undo:) key:@"z"];
    NSMenuItem *redo=[self item:edit title:@"Redo" action:@selector(redo:) key:@"Z"];
    redo.keyEquivalentModifierMask=NSEventModifierFlagCommand|NSEventModifierFlagShift;
    [edit addItem:[NSMenuItem separatorItem]];
    [self item:edit title:@"Cut" action:@selector(cut:) key:@"x"];
    [self item:edit title:@"Copy" action:@selector(copy:) key:@"c"];
    [self item:edit title:@"Paste" action:@selector(paste:) key:@"v"];
    [self item:edit title:@"Select All" action:@selector(selectAll:) key:@"a"];
}
- (NSButton *)button:(NSString *)title action:(SEL)action x:(CGFloat)x {
    NSButton *b=[NSButton buttonWithTitle:title target:self action:action];
    b.frame=NSMakeRect(x,700-40,100,30);b.autoresizingMask=NSViewMinYMargin;
    [self.window.contentView addSubview:b];return b;
}
- (void)applicationWillFinishLaunching:(NSNotification *)notification {
    (void)notification;self.active=-1;[self menus];
    self.window=[[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,1100,700)
        styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskMiniaturizable|NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    self.window.delegate=self;self.window.minSize=NSMakeSize(700,400);self.window.releasedWhenClosed=NO;
    [self button:@"Open ZIP" action:@selector(openDocument:) x:8];
    self.saveButton=[self button:@"Save" action:@selector(saveDocument:) x:116];
    self.saveAsButton=[self button:@"Save As…" action:@selector(saveDocumentAs:) x:224];
    NSSplitView *split=[[NSSplitView alloc] initWithFrame:NSMakeRect(0,28,1100,624)];
    split.vertical=YES;split.dividerStyle=NSSplitViewDividerStyleThin;
    split.autoresizingMask=NSViewWidthSizable|NSViewHeightSizable;[self.window.contentView addSubview:split];
    NSScrollView *left=[[NSScrollView alloc] initWithFrame:NSMakeRect(0,0,140,624)];
    left.hasVerticalScroller=YES;left.hasHorizontalScroller=YES;
    self.table=[[NSTableView alloc] initWithFrame:left.bounds];
    NSTableColumn *column=[[NSTableColumn alloc] initWithIdentifier:@"entry"];column.width=600;column.editable=NO;
    [self.table addTableColumn:column];self.table.headerView=nil;self.table.rowHeight=26;
    self.table.dataSource=self;self.table.delegate=self;left.documentView=self.table;[split addSubview:left];
    NSScrollView *right=[[NSScrollView alloc] initWithFrame:NSMakeRect(141,0,959,624)];
    right.hasVerticalScroller=YES;right.hasHorizontalScroller=YES;
    self.editor=[[NSTextView alloc] initWithFrame:right.bounds];self.editor.delegate=self;
    self.editor.richText=NO;self.editor.allowsUndo=YES;self.editor.editable=NO;
    self.editor.font=[NSFont monospacedSystemFontOfSize:13 weight:NSFontWeightRegular];
    self.editor.automaticQuoteSubstitutionEnabled=NO;self.editor.automaticDashSubstitutionEnabled=NO;
    self.editor.automaticTextReplacementEnabled=NO;self.editor.continuousSpellCheckingEnabled=NO;
    self.editor.textContainerInset=NSMakeSize(12,12);
    self.editor.horizontallyResizable=YES;self.editor.verticallyResizable=YES;
    self.editor.maxSize=NSMakeSize(CGFLOAT_MAX,CGFLOAT_MAX);
    self.editor.autoresizingMask=NSViewWidthSizable;
    self.editor.textContainer.containerSize=NSMakeSize(CGFLOAT_MAX,CGFLOAT_MAX);
    self.editor.textContainer.widthTracksTextView=NO;right.documentView=self.editor;[split addSubview:right];
    [split setPosition:140 ofDividerAtIndex:0];
    self.status=[NSTextField labelWithString:@"Open a ZIP and choose a text file."];
    self.status.frame=NSMakeRect(10,4,1080,20);self.status.autoresizingMask=NSViewWidthSizable;
    self.status.lineBreakMode=NSLineBreakByTruncatingMiddle;[self.window.contentView addSubview:self.status];
    [self updateTitle];[self.window center];[self.window makeKeyAndOrderFront:nil];
}
- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;[NSApp activateIgnoringOtherApps:YES];
    NSArray<NSString *> *args=NSProcessInfo.processInfo.arguments;
    if(args.count>1&&![args[1] hasPrefix:@"-"])[self openPath:args[1]];
}
- (void)dealloc {ze_close(_archive);}
@end
int main(int argc,char **argv) {
    int help_status=ze_help_dispatch(argc,argv);if(help_status>=0)return help_status;
    int terminal_status=ze_terminal_dispatch(argc,argv);if(terminal_status>=0)return terminal_status;
    int vim_status=ze_vim_dispatch(argc,argv);if(vim_status>=0)return vim_status;
    @autoreleasepool {
        NSApplication *app=[NSApplication sharedApplication];[app setActivationPolicy:NSApplicationActivationPolicyRegular];
        Zedit *delegate=[Zedit new];app.delegate=delegate;[app run];
    }
    return 0;
}
