#include <Windows.h>

int main()
{
    // Keep the disposable process alive until ProcDump has attached, then raise an unhandled AV.
    while (!IsDebuggerPresent())
    {
        Sleep(50);
    }

    volatile int* const invalidAddress = nullptr;
    *invalidAddress = 1;
    return 0;
}
