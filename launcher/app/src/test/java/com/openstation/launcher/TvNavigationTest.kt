package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class TvNavigationTest {
    @Test fun onlyANewPressAtTheRightEdgeExitsMusic() {
        assertFalse(TvNavigation.leaveShelf(0,1,0))
        assertTrue(TvNavigation.leaveShelf(1,1,0))
        assertTrue(TvNavigation.leaveShelf(0,0,0))
        assertFalse(TvNavigation.leaveShelf(13,13,1))
        assertFalse(TvNavigation.leaveShelf(-1,-1,0))
        for(count in 0..3) {
            for(id in 0..22) {
                val edge = id == 4 || id == 22 || (count > 0 && id == count + 12)
                assertEquals(edge,TvNavigation.leavePlayer(id,count,0))
                assertFalse(TvNavigation.leavePlayer(id,count,1))
            }
        }
        // Seeking, opening the menu and moving within rows keep their existing keys.
        assertEquals(5,TvNavigation.move(5,1,0,0))
        assertEquals(8,TvNavigation.move(0,-1,0,3))
        assertEquals(14,TvNavigation.move(13,1,0,3))
    }

    @Test fun loginGateLeavesServiceChooserAndSettingsAvailable() {
        for(id in TvNavigation.drawerTargets){
            assertEquals(id!=11 && id!=16,TvNavigation.requiresLogin(id,false))
            assertFalse(TvNavigation.requiresLogin(id,true))
        }
        assertFalse(TvNavigation.requiresLogin(20,false))
    }

    @Test fun allStockServicesAreReachable(){
        assertEquals(listOf("Яндекс Музыка","Spotify","SoundCloud","Qobuz","Tidal","Интернет-радио"),
            TvNavigation.services.map{MusicHomeDisplayPolicy.sourceLabel(it)})
    }

    @Test fun artistIdsFollowCreditsAcrossSnapshots() {
        val input=org.json.JSONObject("""{"id":11,"artists":[{"name":"A, B","id":13},{"name":""},{"name":"C"},{"name":"D","id":"17"}]}""")
        val track=YmTrack.fromApiJson(input)!!
        val expected=listOf(YmArtist("A, B","13"),YmArtist("C"),YmArtist("D","17"))
        assertEquals(expected,track.credits)
        val json=track.toJson()
        assertEquals(expected,YmTrack.fromSnapshotJson(json)!!.credits)
        json.remove("artistIds")
        assertEquals(expected.map{it.copy(id="")},YmTrack.fromSnapshotJson(json)!!.credits)
    }

    @Test fun replayMovesOnlyThatTrackToFront() {
        assertEquals(listOf("2","1","3"),TvNavigation.recentIds("2",listOf("1","2","3","")))
        assertEquals(40,TvNavigation.recentIds("0",(1..50).map{it.toString()}).size)
    }

    @Test fun artistNamesPreservePunctuationAndOrder() {
        val names=listOf("Tyler, The Creator","A & B")
        assertEquals(names,TvNavigation.artistChoices("ignored",names+names))
    }

    @Test fun legacyArtistLabelsStillWork() {
        assertEquals(listOf("A","B"),TvNavigation.artistChoices("A, B",emptyList()))
        assertEquals(listOf("A"),TvNavigation.artistChoices("A",emptyList()))
        assertTrue(TvNavigation.artistChoices("",emptyList()).isEmpty())
    }

    @Test fun eachCategoryAppearsBeforeSecondResult() {
        val groups=listOf(listOf(1,2),emptyList(),listOf(3,4),listOf(5))
        assertEquals(listOf(1,3,5,2,4), TvNavigation.searchOrder(groups,true))
        assertEquals(listOf(1,2,3,4,5), TvNavigation.searchOrder(groups,false))
    }

    @Test fun musicBrowserNeverTimesOut() {
        assertFalse(TvNavigation.listening(true,true,15,60000))
        assertFalse(TvNavigation.listening(false,false,15,60000))
        assertFalse(TvNavigation.listening(true,false,0,60000))
        assertFalse(TvNavigation.listening(true,false,15,14999))
        assertTrue(TvNavigation.listening(true,false,15,15000))
    }

    @Test fun railCanOpenEveryDrawerSection() {
        val targets=TvNavigation.drawerTargets
        assertTrue(targets.containsAll((8..11).toList()))
        assertEquals(targets.size, targets.distinct().size)
        assertTrue(targets.containsAll(listOf(16,17,7,1)))
    }

    @Test fun listeningPersistsAcrossMediaEvents(){
        listOf(0,85,86,87,88,126,127).forEach { assertTrue(TvNavigation.keepListening(true,it)) }
        listOf(4,19,20,111).forEach { assertFalse(TvNavigation.keepListening(true,it)) }
    }

    @Test fun onlyMusicSaverTurnsArrowsIntoTrackControls() {
        assertEquals(88, TvNavigation.listeningTransport(true, 21))
        assertEquals(87, TvNavigation.listeningTransport(true, 22))
        listOf(21,22).forEach {
            assertTrue(TvNavigation.keepListening(true,it))
            assertEquals(it, TvNavigation.listeningTransport(false,it))
        }
        listOf(4,19,20,23,85,86,87,88,126,127).forEach {
            assertEquals(it, TvNavigation.listeningTransport(true,it))
        }
    }

    @Test fun queueEditsKeepPlayingIndex(){
        assertNull(TvNavigation.insertionIndex(-1,0,true))
        assertEquals(3,TvNavigation.insertionIndex(2,15,true))
        assertEquals(15,TvNavigation.insertionIndex(2,15,false))
        assertEquals(15,TvNavigation.insertionIndex(14,15,true))
    }

    @Test fun albumDirectlyBelowPause() {
        for(n in 0..3) {
            assertEquals(6,TvNavigation.move(2,0,1,n))
            assertEquals(2,TvNavigation.move(6,0,-1,n))
            assertEquals(7,TvNavigation.move(6,1,0,n))
        }
    }

    @Test fun seekDoesNotMoveFocus() {
        assertEquals(5,TvNavigation.move(2,0,-1,3))
        assertEquals(5,TvNavigation.move(5,-1,0,3))
        assertEquals(2,TvNavigation.move(5,0,1,3))
    }

    @Test fun allVisibleControlsReachableFromEveryControl() {
        for(n in 0..3) {
            val ids = (0..12+n).toSet()
            for(start in ids) {
                val seen = mutableSetOf(start)
                repeat(ids.size) {
                    for(i in seen.toList()) for((x,y) in listOf(1 to 0,-1 to 0,0 to 1,0 to -1))
                        seen.add(TvNavigation.move(i,x,y,n))
                }
                assertEquals(ids,seen)
            }
        }
    }

    @Test fun onlyNewSessionsOrHotplugOpenOnVisibleHome() {
        fun open(auto:Boolean=true,home:Boolean=true,modal:Boolean=false,on:Boolean=true,
                 cable:Boolean=true,start:Boolean=true,plug:Boolean=false) =
            TvNavigation.mayOpen(auto,home,modal,on,cable,start,plug)
        assertTrue(open())
        assertTrue(open(start=false,plug=true))
        assertFalse(open(start=false))
        assertFalse(open(auto=false))
        assertFalse(open(home=false))
        assertFalse(open(modal=true))
        assertFalse(open(on=false))
        assertFalse(open(cable=false))
    }
}
