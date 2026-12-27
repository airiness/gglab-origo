#include <origo/capture/Submission.h>

int main()
{
    using namespace origo::capture;
    constexpr GraphId kProducer{1, 1, 1, 1, 10};
    constexpr SubmittedGraph kOutput{{1, 1, 2, 2, 11}};
    constexpr uint64_t kColorRevision = 3;
    Submission operation{{kProducer}, kColorRevision};
    if (operation.BindOutput(kOutput, kProducer.point, kColorRevision - 1, false))
    {
        return 1;
    }
    return operation.BindOutput(kOutput, kProducer.point, kColorRevision, false) &&
                   operation.presentation == Presentation::Offscreen
               ? 0
               : 1;
}
