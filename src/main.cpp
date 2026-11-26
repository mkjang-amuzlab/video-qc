#include <cstdio>
#include <cstring>

extern "C" {
#include <libavutil/avutil.h>
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--version") == 0) {
        std::printf("vqa %s (FFmpeg %s)\n", VQA_VERSION, av_version_info());
        return 0;
    }
    std::fprintf(stderr, "usage: vqa --version\n");
    return 2;
}
