// Local emulator smoke check for a staged Android service tree.
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>

int main(int argc, char** argv)
{
    if (argc < 2 || access("share/Lagom/ladybird/about-pages/settings.html", R_OK)) {
        fprintf(stderr, "Missing Gribble settings or library list\n");
        return 2;
    }
    for (int i = 1; i < argc; ++i) {
        if (!dlopen(argv[i], RTLD_NOW | RTLD_LOCAL)) {
            fprintf(stderr, "%s: %s\n", argv[i], dlerror());
            return 1;
        }
    }
    printf("Loaded %d Android libraries and found Gribble settings\n", argc - 1);
    return 0;
}
