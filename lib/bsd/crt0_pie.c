#include <stddef.h>
#include <stdlib.h>

extern char **environ;
extern int main(int argc, char **argv, char **envp);

int _start(int argc, char **argv);

int _start(int argc, char **argv)
{
    if (argc > 0 && argv != NULL && argv[0] != NULL) {
        setprogname(argv[0]);
    }
    return main(argc, argv, environ);
}
