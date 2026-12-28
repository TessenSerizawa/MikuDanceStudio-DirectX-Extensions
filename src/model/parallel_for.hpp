// Sleep-friendly replacement for `#pragma omp parallel for`.
//
// MSVC's OpenMP runtime (vcomp) keeps its worker threads spin-waiting after
// every parallel region.  Skinning runs a region every frame, so at 60 fps
// the workers never get to sleep and keep every core near 100 % although the
// actual work takes well under a millisecond.  This helper splits the range
// into contiguous chunks (like OpenMP's default static schedule), runs them
// on the Windows thread pool and on the calling thread, and returns when all
// are done; idle pool threads block instead of spinning.  Iterations must be
// independent, as they already had to be for the OpenMP loop, so the results
// are identical.
#pragma once

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <type_traits>

namespace mikudancestudio {

template <typename Body> void ParallelFor(int count, Body&& body) {
    if (count <= 0)
        return;
    static const int processors = [] {
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        return static_cast<int>((std::max)(1ul, info.dwNumberOfProcessors));
    }();
    constexpr int kMinChunk = 256; // below this the hand-off costs more than it saves
    const int chunks = (std::min)(processors, (count + kMinChunk - 1) / kMinChunk);
    if (chunks <= 1) {
        for (int i = 0; i < count; ++i)
            body(i);
        return;
    }

    using Function = std::remove_reference_t<Body>;
    struct Context {
        Function* body;
        int count;
        int chunks;
        std::atomic<int> next{0};
        void Run() {
            for (int k = next.fetch_add(1); k < chunks; k = next.fetch_add(1)) {
                const int begin = static_cast<int>(static_cast<long long>(count) * k / chunks);
                const int end = static_cast<int>(static_cast<long long>(count) * (k + 1) / chunks);
                for (int i = begin; i < end; ++i)
                    (*body)(i);
            }
        }
        static void CALLBACK Work(PTP_CALLBACK_INSTANCE, PVOID context, PTP_WORK) {
            static_cast<Context*>(context)->Run();
        }
    };
    Context context{&body, count, chunks};
    PTP_WORK work = CreateThreadpoolWork(&Context::Work, &context, nullptr);
    if (work == nullptr) {
        context.Run(); // no pool: everything on this thread
        return;
    }
    for (int i = 1; i < chunks; ++i)
        SubmitThreadpoolWork(work);
    context.Run();
    WaitForThreadpoolWorkCallbacks(work, FALSE);
    CloseThreadpoolWork(work);
}

} // namespace mikudancestudio
