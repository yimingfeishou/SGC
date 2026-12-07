#include "platform.hpp"

#if SGC_PLATFORM_LINUX

#include "../driver/entry.hpp"
#include <pthread.h>
#include <string>
#include <vector>

namespace {

    struct CompilerThreadState {
        const std::vector<std::wstring>* arguments = nullptr;
        int result = 1;
    };

    void* run_compiler_thread(void* data) {
        gallt::pal::install_stack_guard();
        CompilerThreadState* state = static_cast<CompilerThreadState*>(data);
        state->result = gallt::sgc_main(*state->arguments);
        return nullptr;
    }

}

int main(int argc, char* argv[]) {
    std::vector<std::wstring> arguments;

    if (argc > 0) {
        arguments.reserve(static_cast<std::size_t>(argc));
    }

    for (int index = 0; index < argc; ++index) {
        arguments.emplace_back(gallt::pal::to_wide(argv[index]));
    }

    CompilerThreadState state;
    state.arguments = &arguments;
    pthread_attr_t attributes;

    if (pthread_attr_init(&attributes) != 0) {
        gallt::pal::install_stack_guard();
        return gallt::sgc_main(arguments);
    }

    constexpr std::size_t kCompilerStackSize = 512u * 1024u * 1024u;

    if (pthread_attr_setstacksize(&attributes, kCompilerStackSize) != 0) {
        pthread_attr_destroy(&attributes);
        gallt::pal::install_stack_guard();
        return gallt::sgc_main(arguments);
    }

    pthread_t thread;

    if (pthread_create(&thread, &attributes, run_compiler_thread, &state) != 0) {
        pthread_attr_destroy(&attributes);
        gallt::pal::install_stack_guard();
        return gallt::sgc_main(arguments);
    }

    pthread_attr_destroy(&attributes);
    pthread_join(thread, nullptr);
    return state.result;
}

#endif
