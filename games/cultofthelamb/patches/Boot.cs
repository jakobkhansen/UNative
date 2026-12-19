// Cult of the Lamb's one entry point (entrypoints.json): a hidden, permanent
// object carrying the runtime's behaviours, made before the first scene loads.
//
// The performance overlay is not here: it is core's `perf` module, which
// bootstraps itself from its own entry point.

using System;
using Unity.Jobs.LowLevel.Unsafe;
using UnityEngine;

namespace CotlAndroid
{
    public static class Boot
    {
        const int MaxJobWorkers = 2;

        [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.BeforeSceneLoad)]
        public static void Init()
        {
            JobsUtility.JobWorkerCount = Math.Min(JobsUtility.JobWorkerCount, MaxJobWorkers);
            var host = new GameObject("CotlAndroid");
            host.hideFlags = HideFlags.HideAndDontSave;
            UnityEngine.Object.DontDestroyOnLoad(host);
            host.AddComponent<ScreenKeeper>();
            host.AddComponent<ControllerMappings>();
            host.AddComponent<InputDiagnostics>();
            host.AddComponent<GraphicsDiagnostics>();
            host.AddComponent<TranslucentBlur>();
            PerformanceMode.AttachIfEnabled(host);
        }
    }
}
