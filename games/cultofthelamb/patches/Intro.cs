using UnityEngine;

namespace CotlAndroid
{
    public static class Intro
    {
        public static bool Skip()
        {
            bool skip = UnityNative.Settings.GetBool("skip_intro", false);
            if (skip) Debug.Log("CotlAndroid: skipping the intro");
            return skip;
        }
    }
}
