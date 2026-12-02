#ifndef ZEDIT_VIM_MODE_H
#define ZEDIT_VIM_MODE_H
/* -1: no Vim mode flag; otherwise the mode's exit status. */
#ifdef _WIN32
int ze_vim_dispatch_windows(void);
#else
int ze_vim_dispatch(int argc, char **argv);
#endif
#endif
