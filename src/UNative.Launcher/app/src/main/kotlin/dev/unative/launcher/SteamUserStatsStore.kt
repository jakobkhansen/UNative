// SteamUserStatsStore — writes a user's stats to Steam (ClientStoreUserStats2).
//
// JavaSteam's own SteamUserStats reads stats (getUserStats) but cannot write
// them. Steam keeps achievements as bits of "achievement block" stats, so
// unlocking one is storing its block with the bit set. The protobufs ship
// with JavaSteam; this handler only sends the request and routes the reply
// back to the job that asked. Add it with SteamClient.addHandler BEFORE
// connecting: the client walks its handlers (a plain HashMap) on the network
// thread, and adding one while connected can throw there and drop the
// connection.

package dev.unative.launcher

import `in`.dragonbra.javasteam.base.ClientMsgProtobuf
import `in`.dragonbra.javasteam.base.IPacketMsg
import `in`.dragonbra.javasteam.enums.EMsg
import `in`.dragonbra.javasteam.enums.EResult
import `in`.dragonbra.javasteam.protobufs.steamclient.SteammessagesClientserverUserstats.CMsgClientStoreUserStats2
import `in`.dragonbra.javasteam.protobufs.steamclient.SteammessagesClientserverUserstats.CMsgClientStoreUserStatsResponse
import `in`.dragonbra.javasteam.steam.handlers.ClientMsgHandler
import `in`.dragonbra.javasteam.steam.steamclient.callbackmgr.CallbackMsg
import `in`.dragonbra.javasteam.types.AsyncJobSingle
import `in`.dragonbra.javasteam.types.SteamID

class SteamUserStatsStore : ClientMsgHandler() {

    /** Steam's answer to a store. [failedValidation]: stat id to the value Steam kept instead. */
    class StoredCallback(packetMsg: IPacketMsg) : CallbackMsg() {
        val result: EResult
        val crcStats: Int
        val outOfDate: Boolean
        val failedValidation: Map<Int, Int>

        init {
            val msg = ClientMsgProtobuf<CMsgClientStoreUserStatsResponse.Builder>(
                CMsgClientStoreUserStatsResponse::class.java,
                packetMsg,
            )
            jobID = msg.targetJobID
            result = EResult.from(msg.body.eresult)
            crcStats = msg.body.crcStats
            outOfDate = msg.body.statsOutOfDate
            failedValidation = msg.body.statsFailedValidationList.associate { it.statId to it.revertedStatValue }
        }
    }

    /**
     * Stores [stats] (stat id to raw 32-bit value) for [user] in [appId].
     * [crcStats] is the one getUserStats returned with the values these were
     * derived from.
     */
    fun store(appId: Int, user: SteamID, crcStats: Int, stats: Map<Int, Int>): AsyncJobSingle<StoredCallback> {
        val msg = ClientMsgProtobuf<CMsgClientStoreUserStats2.Builder>(
            CMsgClientStoreUserStats2::class.java,
            EMsg.ClientStoreUserStats2,
        ).apply {
            sourceJobID = client.getNextJobID()
            body.gameId = appId.toLong()
            body.settorSteamId = user.convertToUInt64()
            body.setteeSteamId = user.convertToUInt64()
            body.crcStats = crcStats
            for ((id, value) in stats) {
                body.addStats(CMsgClientStoreUserStats2.Stats.newBuilder().setStatId(id).setStatValue(value))
            }
        }
        client.send(msg)
        return AsyncJobSingle(client, msg.sourceJobID)
    }

    override fun handleMsg(packetMsg: IPacketMsg) {
        if (packetMsg.msgType == EMsg.ClientStoreUserStatsResponse) client.postCallback(StoredCallback(packetMsg))
    }
}
