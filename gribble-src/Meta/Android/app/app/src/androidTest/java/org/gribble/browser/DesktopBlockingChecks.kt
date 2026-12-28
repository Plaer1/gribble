package org.gribble.browser

import android.net.Uri
import org.gribble.browser.data.UserSettings
import org.gribble.browser.data.desktopBlocking
import org.gribble.browser.data.prepareBlockingChanges
import org.gribble.browser.engine.FilterLists
import org.gribble.browser.engine.GribbleFilter
import org.gribble.browser.engine.Subscription
import org.json.JSONArray

internal fun desktopBlockingChecks(prefs: UserSettings, fixture: Subscription) = with(prefs) {
    FilterLists.persist(this, listOf(fixture.copy(enabled = true)))
    val savedRules = filterRules
    val enabled = useMyFilters
    try {
        useMyFilters = true
        filterRules = "fixture.invalid##+js(set-constant, probeValue, true)\nfixture.invalid##div.fixture:has-text(Sponsored)"
        GribbleFilter.configure(this)
        GribbleFilter.ready()
        val resources = checkNotNull(GribbleFilter.pageResources("https://fixture.invalid/".toByteArray()))
        check("probeValue" in resources[0].decodeToString())
        check("Sponsored" in resources[1].decodeToString())
    } finally {
        filterRules = savedRules
        useMyFilters = enabled
    }
    blockFacebook = true
    val state = desktopBlocking().put("enabled", true).put("enableMyFilters", true)
        .put("blockCspReports",true).put("disablePrefetching",true)
        .put("customFilters", "||social.example^\$image\n@@||social.example^\$image,tag=fb-embeds")
        .put("dynamicRules", "source.example dynamic.example * block")
        .put("disabledSites", JSONArray(listOf("trusted.example")))
        .put("socialEmbedTags", JSONArray())
    state.getJSONArray("localLists").getJSONObject(0).put("enabled", false)
    prepareBlockingChanges(state)(this)
    fun blocked(host: String, site: String = "source.example"): Boolean {
        GribbleFilter.configure(this)
        val result = GribbleFilter.blocked(Uri.parse("https://$host/image.png"), "https://$site/", "image", "GET", false)
        check(GribbleFilter.failure.value.isEmpty())
        return result
    }
    check(blockCspReports && disablePrefetching && desktopBlocking().getBoolean("blockCspReports"))
    check(!starterFilters && blocked("fixture.invalid") && blocked("social.example"))
    check(blocked("dynamic.example"))
    // Match Settings::content_blocker_enabled_for_site in the desktop Hub.
    check(!blocked("fixture.invalid", "trusted.example"))
    check(!blocked("fixture.invalid", "TRUSTED.example."))
    check(blocked("fixture.invalid", "sub.trusted.example"))
    check(blocked("fixture.invalid", "untrusted.example"))
    state.put("socialEmbedTags", JSONArray(listOf("fb-embeds", "linked-in-embeds")))
    state.getJSONArray("localLists").getJSONObject(1).put("enabled", false)
    val apply = prepareBlockingChanges(state)
    val refreshed = fixture.copy(updated = fixture.updated + 1)
    FilterLists.persist(this, listOf(refreshed))
    apply(this)
    check(FilterLists.saved(subscriptions).single() == refreshed.copy(enabled = false))
    check(!blocked("fixture.invalid") && !blocked("social.example") && blockFacebook && embedMask == 5)
    check(desktopBlocking().getJSONArray("socialEmbedTags").length() == 2)
    state.put("enabled", false).put("dynamicRules", "broken")
    check(runCatching { prepareBlockingChanges(state) }.isFailure && blockContent)
    state.put("dynamicRules", "").put("blockCspReports",true).put("disablePrefetching",true)
        .put("customFilters", "x".repeat(65537))
    check(runCatching { prepareBlockingChanges(state) }.isFailure && blockContent)
}
