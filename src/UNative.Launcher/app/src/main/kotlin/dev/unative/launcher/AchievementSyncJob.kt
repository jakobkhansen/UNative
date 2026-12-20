// AchievementSyncJob — sends unlocks that are waiting, once there is a network.
//
// Scheduled with JobScheduler whenever a sync could not reach Steam with
// unlocks still waiting, and by the home screen when it finds any. The system
// runs it as soon as the device has a network, launcher open or not, retrying
// with backoff while Steam stays out of reach. It runs in ":launcher" (see the
// manifest), never in the game's process.

package dev.unative.launcher

import android.app.job.JobInfo
import android.app.job.JobParameters
import android.app.job.JobScheduler
import android.app.job.JobService
import android.content.ComponentName
import android.content.Context
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch

class AchievementSyncJob : JobService() {

    private var work: Job? = null

    override fun onStartJob(params: JobParameters): Boolean {
        work = CoroutineScope(Dispatchers.IO).launch {
            val again = runCatching { AchievementSync.syncWaiting(applicationContext) }.getOrDefault(true)
            jobFinished(params, again)
        }
        return true
    }

    override fun onStopJob(params: JobParameters): Boolean {
        work?.cancel()
        return true
    }

    companion object {
        private const val ID = 0x41434831

        fun schedule(context: Context) {
            runCatching {
                val scheduler = context.getSystemService(JobScheduler::class.java) ?: return
                val job = JobInfo.Builder(ID, ComponentName(context, AchievementSyncJob::class.java))
                    .setRequiredNetworkType(JobInfo.NETWORK_TYPE_ANY)
                    .setBackoffCriteria(60_000L, JobInfo.BACKOFF_POLICY_EXPONENTIAL)
                    .build()
                if (scheduler.getPendingJob(ID) == null) scheduler.schedule(job)
            }.onFailure { LauncherLog.log("achievements: could not schedule the sync job: ${it.message}") }
        }

        /** From the home screen: off the main thread, as it reads every game's files. */
        fun scheduleIfWaiting(context: Context) {
            if (AchievementSync.anyWaiting(context)) schedule(context)
        }
    }
}
