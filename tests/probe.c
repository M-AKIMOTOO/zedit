#define _POSIX_C_SOURCE 200809L
#include "zip.h"
#include <stdio.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <fcntl.h>
#endif
#include <stdlib.h>
#include <string.h>
static int abort_on_second(ze_archive *a,size_t i,ze_replacement *edit,void *context,char *e,size_t en) {
    (void)context;
    if(i==0)return ze_prepare_text(a,i,"first pending edit",edit,e,en);
    snprintf(e,en,"stopped during rewrite");
    return 0;
}
int main(int argc,char **argv) {
    if(argc<3)return 2;
    char error[256];ze_archive *a=ze_open(argv[2],error,sizeof(error));
    if(!a){fprintf(stderr,"%s\n",error);return 1;}
    int ok=1;
    if(!strcmp(argv[1],"dump")&&argc==4) {
        size_t i=(size_t)strtoul(argv[3],NULL,10);char *text=ze_text(a,i,error,sizeof(error));
        if(text){fwrite(text,1,strlen(text),stdout);free(text);}else ok=0;
    } else if(!strcmp(argv[1],"replace")&&argc==6) {
        FILE *f=fopen(argv[4],"rb");if(!f){ze_close(a);return 2;}
        fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);
        char *s=n>=0?malloc((size_t)n+1):NULL;
        if(!s){fclose(f);ze_close(a);return 2;}
        if(fread(s,1,(size_t)n,f)!=(size_t)n){free(s);fclose(f);ze_close(a);return 2;}
        fclose(f);s[n]=0;size_t i=(size_t)strtoul(argv[3],NULL,10);
        ok=ze_set_text(a,i,s,error,sizeof(error));free(s);
        if(ok)ok=ze_save(a,argv[5],error,sizeof(error));
    } else if(!strcmp(argv[1],"copy")&&argc==4) {
        ok=ze_save(a,argv[3],error,sizeof(error));
    } else if(!strcmp(argv[1],"abort-rewrite")&&argc==3) {
        ok=ze_rewrite(a,abort_on_second,NULL,error,sizeof(error));
    } else if(!strcmp(argv[1],"retry")&&argc==4) {
        ok=ze_set_text(a,0,"first edit",error,sizeof(error)) &&
            !ze_save(a,argv[3],error,sizeof(error)) && ze_dirty(a) &&
            ze_save(a,a->path,error,sizeof(error)) && !ze_dirty(a) &&
            ze_set_text(a,1,"second edit",error,sizeof(error)) && ze_save(a,a->path,error,sizeof(error));
    } else if(!strcmp(argv[1],"conflict")&&argc==4) {
        FILE *f=fopen(argv[2],"ab");if(!f){ze_close(a);return 2;}fputc(0,f);fclose(f);
        ok=ze_save(a,argv[3],error,sizeof(error));
#ifndef _WIN32
    } else if(!strcmp(argv[1],"same-size-conflict")&&argc==4) {
        struct stat st;
        if(stat(argv[2],&st)!=0){ze_close(a);return 2;}
        FILE *f=fopen(argv[2],"r+b");
        if(!f){ze_close(a);return 2;}
        /* The fixture has an archive comment. Change one byte, keeping the ZIP valid. */
        if(fseek(f,-1,SEEK_END)!=0){fclose(f);ze_close(a);return 2;}
        int c=fgetc(f);
        if(fseek(f,-1,SEEK_END)!=0||fputc(c^1,f)==EOF){fclose(f);ze_close(a);return 2;}
        fclose(f);
#ifdef __APPLE__
        struct timespec times[2]={st.st_atimespec,st.st_mtimespec};
#else
        struct timespec times[2]={st.st_atim,st.st_mtim};
#endif
        if(utimensat(AT_FDCWD,argv[2],times,0)!=0){ze_close(a);return 2;}
        ok=ze_save(a,argv[3],error,sizeof(error));
#endif
    } else if(!strcmp(argv[1],"open")) {
        /* Parsing alone is useful for corrupt-structure fixtures. */
    } else {ze_close(a);return 2;}
    if(!ok)fprintf(stderr,"%s\n",error);
    ze_close(a);return ok?0:1;
}
