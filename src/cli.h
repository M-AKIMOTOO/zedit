#ifndef ZEDIT_CLI_H
#define ZEDIT_CLI_H

/* Return -1 when help was not requested. */
#ifdef _WIN32
int ze_help_dispatch_windows(void);
#else
int ze_help_dispatch(int argc, char *const argv[]);
#endif

#endif
