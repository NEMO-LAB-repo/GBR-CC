/*++

    Licensed under the MIT License.

Abstract:

    Location of the GBR-CC experiment logs.

    Logs go to $MSQUIC_LOG_DIR, or to artifacts/bbr_logs under the working
    directory when it is unset. If the directory does not exist the open fails
    and callers skip logging.

--*/

#pragma once

#include <stdio.h>
#include <stdlib.h>

#define QUIC_LOG_PATH_MAX 512

static inline const char*
QuicLogGetDir(void) {
    const char* Dir = getenv("MSQUIC_LOG_DIR");
    return (Dir != NULL && Dir[0] != '\0') ? Dir : "artifacts/bbr_logs";
}

//
// Returns 0 on success, or -1 (and an empty path) if the path does not fit.
//
static inline int
QuicLogGetPath(char* Path, size_t PathSize, const char* FileName) {
    int Length = snprintf(Path, PathSize, "%s/%s", QuicLogGetDir(), FileName);
    if (Length < 0 || (size_t)Length >= PathSize) {
        Path[0] = '\0';
        return -1;
    }
    return 0;
}

static inline FILE*
QuicLogOpen(const char* FileName, const char* Mode) {
    char Path[QUIC_LOG_PATH_MAX];
    if (QuicLogGetPath(Path, sizeof(Path), FileName) != 0) {
        return NULL;
    }
    return fopen(Path, Mode);
}
