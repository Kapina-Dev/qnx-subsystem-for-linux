#include "linux_resolv.h"

#include <string.h>

#define PREFIX "nameserver_"
#define PREFIX_LENGTH (sizeof(PREFIX) - 1)

size_t linux_resolv_size(const char *qnx_resolve)
{
    /* Each line keeps its length ("nameserver_" -> "nameserver "), plus a
       newline the last line may lack, or the no-resolver comment. */
    size_t length = qnx_resolve ? strlen(qnx_resolve) : 0;
    return length + sizeof(LINUX_RESOLV_NONE) + 2;
}

static int append(char *out, size_t size, size_t *used, const char *text,
    size_t length)
{
    if (*used + length + 1 > size) return -1;
    memcpy(out + *used, text, length);
    *used += length;
    out[*used] = 0;
    return 0;
}

int linux_resolv_format(const char *qnx_resolve, char *out, size_t size)
{
    const char *line = qnx_resolve ? qnx_resolve : "";
    size_t used = 0;

    if (size == 0) return -1;
    out[0] = 0;
    while (*line) {
        const char *end = strchr(line, '\n');
        size_t length = end ? (size_t)(end - line) : strlen(line);

        if (length > PREFIX_LENGTH &&
                memcmp(line, PREFIX, PREFIX_LENGTH) == 0) {
            if (append(out, size, &used, "nameserver ", 11) != 0 ||
                    append(out, size, &used, line + PREFIX_LENGTH,
                        length - PREFIX_LENGTH) != 0 ||
                    append(out, size, &used, "\n", 1) != 0)
                return -1;
        }
        line += length;
        if (*line == '\n') ++line;
    }
    if (used == 0 && append(out, size, &used, LINUX_RESOLV_NONE,
            sizeof(LINUX_RESOLV_NONE) - 1) != 0)
        return -1;
    return (int)used;
}
