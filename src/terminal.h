#ifndef ZEDIT_TERMINAL_H
#define ZEDIT_TERMINAL_H
int ze_terminal_dispatch(int argc, char **argv);
#ifdef _WIN32
int ze_terminal_dispatch_windows(void);
#endif
#endif
