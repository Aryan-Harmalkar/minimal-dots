// The game frame counter: libnfps (loaded into a game by nfps) adds one per drawn frame, nbar's overlay reads it.
#pragma once
#include "xdg.hpp"
#include <cstdint>
#include <fcntl.h>
#include <unistd.h>

inline std::string fps_counter_file() { return runtime_dir() + "/niri-dots-fps"; }

inline uint64_t fps_counter_read() {  // 0 = no game has counted yet
    uint64_t n = 0;
    int fd = open(fps_counter_file().c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { if (pread(fd, &n, sizeof n, 0) != sizeof n) n = 0; close(fd); }
    return n;
}
