#ifndef MICROS_USER_COMMANDS_INTERNAL_H
#define MICROS_USER_COMMANDS_INTERNAL_H

int micros_echo_run(int argc, char *argv[], char *envp[]);
int micros_cat_run(int argc, char *argv[], char *envp[]);
int micros_ls_run(int argc, char *argv[], char *envp[]);
int micros_ps_run(int argc, char *argv[], char *envp[]);

#endif
