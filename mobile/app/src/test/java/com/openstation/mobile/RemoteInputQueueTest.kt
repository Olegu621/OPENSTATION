package com.openstation.mobile

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class RemoteInputQueueTest {
    private var time = 0L
    private val posts = mutableListOf<Pair<String, JSONObject>>()
    private val replies = java.util.ArrayDeque<() -> Unit>()
    private val input = RemoteInputQueue({ time }) { path, json, done ->
        posts.add(path to JSONObject(json))
        replies.add(done)
    }

    private fun tap(action: String) = input.offer(JSONObject().put("cmd", "key").put("action", action))

    @Test fun bluetoothKeysUseDaemonContractAndKeepOrder() {
        assertTrue(tap("right"))
        tap("center")
        assertEquals(1, posts.size)
        assertEquals("/api/remote/key", posts.first().first)
        assertEquals("right", posts.first().second.getString("action"))
        replies.removeFirst()()
        assertEquals("center", posts.last().second.getString("action"))
        assertFalse(tap(""))
    }

    @Test fun motionMergesUntilClickAndScrollUseTheirOwnFields() {
        tap("home")
        repeat(30) {
            input.offer(JSONObject().put("cmd", "mouse_move").put("dx", 1).put("dy", -2))
        }
        input.offer(JSONObject().put("cmd", "mouse_click").put("button", 1).put("count", 2))
        input.offer(JSONObject().put("cmd", "mouse_scroll").put("dy", -3))
        while (replies.isNotEmpty()) replies.removeFirst()()
        assertEquals(4, posts.size)
        assertTrue(posts.drop(1).all { it.first == "/api/remote/mouse" })
        assertEquals(30, posts[1].second.getInt("dx"))
        assertEquals(-60, posts[1].second.getInt("dy"))
        assertTrue(posts[2].second.getBoolean("click"))
        assertEquals(1, posts[2].second.getInt("button"))
        assertEquals(2, posts[2].second.getInt("count"))
        assertEquals(-3, posts[3].second.getInt("scroll"))
    }

    @Test fun expiredAndReplacedStationNeverReceiveOldTaps() {
        tap("down")
        tap("center")
        time += 2000L
        replies.removeFirst()()
        assertEquals(1, posts.size)
        tap("up")
        tap("power")
        input.clear()
        tap("left")
        tap("right")
        replies.removeFirst()()
        assertEquals(3, posts.size)
        replies.removeFirst()()
        assertEquals(listOf("down", "up", "left", "right"), posts.map { it.second.getString("action") })
    }
}
