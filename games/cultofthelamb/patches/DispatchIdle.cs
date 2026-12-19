using System.Threading;

namespace CotlAndroid
{
    public static class DispatchIdle
    {
        const int SafetyTimeoutMilliseconds = 5;
        static readonly SemaphoreSlim pending = new SemaphoreSlim(0);

        public static bool Wait() => pending.Wait(SafetyTimeoutMilliseconds);

        public static void Wake()
        {
            if (pending.CurrentCount == 0) pending.Release();
        }
    }
}
