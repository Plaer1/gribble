package org.gribble.browser

import org.gribble.browser.engine.AppearancePolicy
import org.json.JSONObject
import org.gribble.browser.data.*
import org.gribble.browser.ui.pages.searchableSections
import org.gribble.browser.ui.pages.ranked
import org.gribble.browser.engine.DynamicRules
import org.gribble.browser.engine.FilterLists
import org.gribble.browser.engine.FilterSource
import android.app.Activity
import android.app.Instrumentation
import android.os.Bundle
import android.webkit.CookieManager
import org.gribble.browser.engine.GribbleEngineBox
import org.gribble.browser.model.BrowserModel
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** Run on a disposable AVD. Exercises the installed ARM library and actual WebViews. */
class BrowserChecks : Instrumentation() {
    private var tilePhase:String?=null
    private var downloadQueueOnly=false
    private var downloadLoopbackOnly=false
    private var selectionOnly=false
    private var audioOnly=false
    private var pressOnly=false
    private var nativeData: String? = null
    private var pageArt: String? = null
    private var siteFixture=false
    private var editorOnly=false
    private var kitchenOnly=false
    private var focusOnly=false
    private var stripOnly=false
    private var colorsOnly=false
    private var sceneModes=false
    private var wallpaperOnly=false
    private var darkOnly=false
    private var dashboardOnly=false
    private var settingsOnly=false
    private var reviewOnly=false
    private var elementsOnly=false
    private var scriptsOnly=false
    private var profileCheck: String?=null
    override fun onCreate(arguments: Bundle?) {
        super.onCreate(arguments)
        tilePhase=arguments?.getString("only")?.takeIf { it in setOf("tile-write","tile-read","trail-write","trail-read") }
        downloadQueueOnly=arguments?.getString("only")=="download-queue"
        downloadLoopbackOnly=arguments?.getString("only")=="download-loopback"
        selectionOnly=arguments?.getString("only")=="selection"
        audioOnly=arguments?.getString("only")=="tab-audio"
        pressOnly=arguments?.getString("only")=="press-target"
        nativeData=arguments?.getString("only")?.takeIf { it in setOf("resolver-form","launch-form","rule-files","search-file","primary-settings","policy-source","gallery-live","timed-editor","block-picker","site-block","site-theme","page-bars","compare-page","detector","pattern-finder","editor-startup","starfield","schedule-live","host-dialogs","host-sheets","inline-preview","scene-choices","scene-editor","dark-drafts","full-editor","ink-picker","profile-order","dark-controls","appearance-overview","renderer-choice","native-playback","native-website-prefs","native-site-fixes","native-blocking","page-find","native-sleep","native-private","native-multiple","native-compare","native-tab","native-data","editor-data","editor-bundled","compatibility","live-compatibility","update-checks") }
        pageArt=arguments?.getString("only")?.takeIf { it in setOf("native-kitchen","native-twemoji","native-art","native-still","native-detect","native-script-on","native-script-off","native-elements") }
        siteFixture=arguments?.getString("only")=="site-fixture"
        editorOnly=arguments?.getString("only")=="desktop-editor"
        kitchenOnly=arguments?.getString("only")=="kitchen-pack"
        focusOnly=arguments?.getString("only")=="focus"
        stripOnly=arguments?.getString("only")=="strip"
        colorsOnly=arguments?.getString("only")=="colors"
        sceneModes=arguments?.getString("only")=="website-scenes"
        wallpaperOnly=arguments?.getString("only")=="loading-wallpaper"
        darkOnly=arguments?.getString("only")=="dark-device"
        dashboardOnly=arguments?.getString("only")=="dashboard"
        settingsOnly=arguments?.getString("only")=="settings-recreate"
        reviewOnly=arguments?.getString("only")=="image-review"
        elementsOnly=arguments?.getString("only")=="elements"
        scriptsOnly=arguments?.getString("only")=="scripts"
        profileCheck=arguments?.getString("profileCheck")
        start()
    }

    private fun ui(block: () -> Unit) {
        var failure: Throwable? = null
        runOnMainSync { runCatching(block).onFailure { failure = it } }
        failure?.let { throw it }
    }

    override fun onStart() {
        val result = Bundle()
        val checks = runCatching {
            val app = targetContext.applicationContext as android.app.Application
            if (downloadLoopbackOnly) { downloadLoopbackChecks(app); return@runCatching }
            if (downloadQueueOnly) {
                downloadBridgeChecks(app)
                downloadQueueChecks(app,::ui)
                return@runCatching
            }
            if (pressOnly) { pressTargetChecks(app,::ui); return@runCatching }
            tilePhase?.let {
                if (it.startsWith("trail-")) trailProcessChecks(app,it,::ui) else tileProcessChecks(app,it,::ui)
                return@runCatching
            }
            if (scriptsOnly) {
                ui { GribbleEngineBox.attach(app) }
                scriptStyleChecks(app,::ui)
                return@runCatching
            }
            if (elementsOnly) {
                ui { GribbleEngineBox.attach(app) }
                elementChecks(app,::ui)
                return@runCatching
            }
            val store = app.getSharedPreferences("gribble_settings", 0)
            val old = store.all
            val library = app.getSharedPreferences("gribble_library",0)
            val originalHistory = library.getString("history",null)
            val originalNextId = library.getLong("nextId",1)
            val engine = arrayOfNulls<GribbleEngineBox>(1)
            lateinit var browser: BrowserModel
            val fixture = FilterLists.install(app.filesDir.resolve("filters"),emptyList(),
                FilterSource("Offline fixture","Local",listOf("Local"),emptyList()),
                FilterLists.read("||fixture.invalid^\ngithub.com##.fixturebox\n##.genericfixture\n##.gribblelate\n##.gribblechanged\n###gribblelateid".byteInputStream()))
            val loaded = CountDownLatch(1)
            val evaluated = CountDownLatch(1)
            var value = ""
            try {
                if (audioOnly) {
                    ui { GribbleEngineBox.attach(app) }
                    tabAudioChecks(app,::ui)
                    return@runCatching
                }
                nativeData?.let { mode ->
                    if (mode == "dark-drafts") { darkDraftChecks(app,::ui); return@runCatching }
                    if (mode == "detector") {
                        val page = startActivitySync(android.content.Intent(app,MainActivity::class.java)
                            .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK))
                        try { navigationAppearanceChecks(page,::ui,quietPage=true) } finally { ui { page.finish() }; waitForIdleSync() }
                        return@runCatching
                    }
                    if (mode == "pattern-finder") { patternFinderChecks(app,::ui); return@runCatching }
                    if (mode == "timed-editor") {
                        runHubEditor(app,::ui,UserSettings(app).desktopDraft(),"privacy","timed-editor","about:settings#privacy")
                        return@runCatching
                    }
                    if (mode == "editor-startup") {
                        val draft = UserSettings(app).desktopDraft()
                        draft.getJSONObject("appearance").put("showHomeButton",false)
                        val saved = runHubEditor(app,::ui,draft,"privacy","editor-startup","about:settings#appearance")
                        check(saved.getJSONObject("appearance").getBoolean("showHomeButton"))
                        return@runCatching
                    }
                    if (mode == "schedule-live") { liveScheduleChecks(app,::ui); return@runCatching }
                    if (mode == "host-dialogs") { hostDialogChecks(app,::ui); return@runCatching }
                    if (mode == "host-sheets") { hostSheetChecks(app,::ui); return@runCatching }
                    if (mode == "inline-preview") { inlinePreviewChecks(app,::ui); return@runCatching }
                    if (mode == "scene-choices") { sceneChoiceChecks(app,::ui); return@runCatching }
                    if (mode == "starfield") { starfieldChecks(app,::ui); return@runCatching }
                    if (mode == "scene-editor") { sceneEditorChecks(app,::ui); return@runCatching }
                    if (mode == "policy-source") { policySourceChecks(app,::ui); return@runCatching }
                    if (mode == "full-editor") { fullEditorChecks(app,::ui); return@runCatching }
                    if (mode == "ink-picker") { inkPickerChecks(app,::ui); return@runCatching }
                    if (mode == "profile-order") { profileOrderChecks(app,::ui); return@runCatching }
                    if (mode == "dark-controls") { darkControlChecks(app,::ui); return@runCatching }
                    if (mode == "gallery-live") { galleryLiveChecks(app,::ui); return@runCatching }
                    if (mode == "resolver-form") {
                        val seed = UserSettings(app).desktopDraft().put("dnsSettings",org.json.JSONObject(SYSTEM_DNS))
                        val saved = runHubEditor(app,::ui,seed,"force-dark","resolver-form","about:settings#advanced")
                        val resolver = checkedDns(saved.getJSONObject("dnsSettings"))
                        check(resolver.getString("server")=="resolver.invalid" && resolver.getInt("port")==8853)
                        check(resolver.getString("type")=="tls" && resolver.getBoolean("dnssec"))
                        return@runCatching
                    }
                    if (mode == "launch-form") {
                        val settings = UserSettings(app)
                        val seed = settings.desktopDraft()
                        seed.getJSONObject("startup").put("mode","last-session").put("homepageURL","about:newtab")
                            .put("startupURLs",org.json.JSONArray()).put("newTabPageMode","dashboard")
                        val saved = runHubEditor(app,::ui,seed,"force-dark","launch-form","about:settings#tabs")
                        val commit = prepareStartupChanges(saved.getJSONObject("startup"))
                        ui { commit(settings) }
                        check(settings.startup=="pages")
                        check(settings.launchPages.lines()==listOf("https://one.invalid/","about:blank","about:newtab","https://two.invalid/read"))
                        check(settings.newTabTarget()=="https://draft.invalid/focused")
                        return@runCatching
                    }
                    if (mode == "rule-files") { ruleFileChecks(app,::ui); return@runCatching }
                    if (mode == "search-file") {
                        val settings = UserSettings(app)
                        val seed = settings.desktopDraft()
                        val search = seed.getJSONObject("searchEngine")
                        search.put("custom",org.json.JSONArray())
                        for (field in listOf("defaultEngineId","privateEngineId","imageEngineId","lastSelectedEngineId"))
                            search.put(field,JSONObject.NULL)
                        val saved = runHubEditor(app,::ui,seed,"force-dark","search-file","about:settings#search")
                        val apply = settings.prepareSearchChanges(saved.getJSONObject("searchEngine"))
                        ui { apply(settings) }
                        val backup = JSONObject(settings.customSearchBackup().decodeToString())
                        check(backup.getJSONArray("engines").also { check(it.length()==1) }.getJSONObject(0).getString("name")=="Fixture engine")
                        return@runCatching
                    }
                    if (mode == "primary-settings") { primarySettingsChecks(app,::ui); return@runCatching }
                    if (mode == "appearance-overview") { appearanceOverviewChecks(app,::ui); return@runCatching }
                    if (mode == "block-picker") { blockPickerChecks(app,::ui); return@runCatching }
                    if (mode == "site-block") { siteBlockingChecks(app,::ui); return@runCatching }
                    if (mode == "site-theme") { siteThemeChecks(app,::ui); return@runCatching }
                    if (mode == "page-bars") { pageBarChecks(app,::ui); return@runCatching }
                    if (mode == "compare-page") { comparePageChecks(app,::ui); return@runCatching }
                    if (mode == "renderer-choice") { rendererChoiceChecks(app,::ui); return@runCatching }
                    if (mode == "native-playback") { nativePlaybackChecks(app,::ui); return@runCatching }
                    if (mode in setOf("native-sleep","native-private","native-multiple","native-compare","native-tab","page-find","native-website-prefs","native-site-fixes","native-blocking")) { nativeTabChecks(app,::ui,mode); return@runCatching }
                    if (mode=="live-compatibility") { liveCompatibilityCheck(app); return@runCatching }
                    nativeDataChecks(app,mode,::ui)
                    return@runCatching
                }
                pageArt?.let { mode ->
                    pageArtFixture(app,mode,::ui)
                    return@runCatching
                }
                if (siteFixture) {
                    store.edit().putString("startup","home").putString("newTabMode","dashboard").commit()
                    val activity=startActivitySync(android.content.Intent(app,MainActivity::class.java)
                        .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
                    siteEditorFixture(activity,::ui)
                    return@runCatching
                }
                if (selectionOnly) {
                    store.edit().putString("startup","dashboard").putString("newTabMode","dashboard").commit()
                    val activity=startActivitySync(android.content.Intent(app,MainActivity::class.java)
                        .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
                    selectionChecks(activity,::ui)
                    return@runCatching
                }
                if (editorOnly) {
                    desktopAppearanceChecks(app)
                    desktopBlockingChecks(org.gribble.browser.data.UserSettings(app), fixture)
                    privacyBridgeChecks(app,::ui)
                    return@runCatching
                }
                if (kitchenOnly || focusOnly || stripOnly || colorsOnly) {
                    store.edit().putString("startup","home").putString("newTabMode","dashboard").commit()
                    val activity=startActivitySync(android.content.Intent(app,MainActivity::class.java)
                        .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
                    if (kitchenOnly) kitchenChecks(activity,::ui)
                    else if (focusOnly) newTabFocusChecks(activity,::ui)
                    else if (stripOnly) stripDeviceChecks(activity,::ui) else colorPickerChecks(activity,::ui)
                    return@runCatching
                }
                if (darkOnly || sceneModes || wallpaperOnly) {
                    store.edit().putString("startup","home").putString("newTabMode","dashboard").commit()
                    val activity=startActivitySync(android.content.Intent(app,MainActivity::class.java)
                        .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
                    if (wallpaperOnly) wallpaperChecks(activity,::ui) else if (sceneModes) websiteSceneChecks(activity,::ui) else darkDeviceChecks(activity,::ui)
                    return@runCatching
                }
                if (dashboardOnly) {
                    store.edit().putString("startup","home").putString("newTabMode","dashboard").commit()
                    val activity=startActivitySync(android.content.Intent(app,MainActivity::class.java)
                        .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
                    dashboardInteraction(activity,::ui)
                    return@runCatching
                }
                if (settingsOnly) {
                    store.edit().putString("startup","home").commit()
                    val activity=startActivitySync(android.content.Intent(app,MainActivity::class.java)
                        .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
                    recreateSettings(activity,::ui)
                    return@runCatching
                }
                if (reviewOnly) {
                    store.edit().putString("startup","home").commit()
                    val foreground = startActivitySync(android.content.Intent(app,MainActivity::class.java)
                        .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK)) as MainActivity
                    try {
                        imageReviewFixture(foreground,::ui)
                    } finally {
                        ui { foreground.finish() }
                        waitForIdleSync()
                    }
                    return@runCatching
                }
                ui {
                    GribbleEngineBox.attach(app)
                    staleProfiles(profileCheck)
                    val model = BrowserModel(app)
                    browser = model
                    engine[0] = model.engine
                    val settings = model.settings
                    val rawCatalog = org.json.JSONArray(org.gribble.browser.engine.SceneAssets.read(app,"patterns.json"))
                    val catalog = List(rawCatalog.length()) { rawCatalog.getJSONObject(it) }
                    val index = searchableSections(catalog,false)
                    settingsPathChecks(catalog)
                    check(index.single { it.match("sepia") }.title == "Light and color")
                    check(index.single { it.match("edge hardness") }.title == "Browser interface")
                    for (term in listOf("status sweep","tactical","sweep direction","right to left"))
                        check(index.filter { it.pattern!=null }.single { it.match(term) }.pattern=="clanker-lcars")
                    check(index.single { it.match("matrix rain") }.pattern == "clanker-matrix-rain")
                    check(index.single { it.match("camera") }.title == "Site access")
                    check(index.ranked("weather").map { it.title } == listOf("Dashboard widgets", "Automatic connections"))
                    check(index.ranked("gpc").single().title == "History and cookies")
                    check(index.none { it.match("current site") })
                    settings.tabsShortcut = true
                    settings.tabsAlias = "tabs"
                    settings.addressSearch = true
                    settings.privateSearch = settings.providers.getValue("Google Images")
                    check((settings.engineRequest("sun",true,false) as SearchRequest.Remote).address.endsWith("q=sun&tbm=isch"))
                    check((settings.engineRequest("@wiki a+b",false,false) as SearchRequest.Remote).address.endsWith("search=a%2Bb"))
                    check(settings.engineRequest("@unknown personal",false,false) is SearchRequest.Error)
                    settings.tabsShortcut = false
                    check(settings.engineRequest("@tabs personal",true,false) is SearchRequest.Error)
                    settings.tabsShortcut = true
                    model.addressFieldText = "@tabs personal"
                    model.submitAddress()
                    check(model.openPage == org.gribble.browser.model.ChromePage.TabSearch && model.localQuery == "personal")
                    check(model.tabs.isEmpty())
                    model.closePage()
                    settings.addressSearch = false
                    check(settings.engineRequest("cat",false,false) is SearchRequest.Error)
                    check(settings.engineRequest("cat",false,true) is SearchRequest.Remote)
                    settings.addressSearch = true
                    val custom = Provider("custom:fixture","Fixture","fixture","https://test.invalid/search","q=%s&type=page")
                    custom.validate()
                    check(custom.request("a+b c").form == "q=a%2Bb+c&type=page")
                    check(runCatching { custom.copy(url="https://%s.example/").validate() }.isFailure)
                    check(runCatching { custom.copy(url="http://example.com/").validate() }.isFailure)
                    settings.searchCatalog = org.json.JSONArray().put(custom.json()).toString()
                    check(settings.engineRequest("@fixture a+b c",false,false) == custom.request("a+b c"))
                    check(settings.providers.size >= 14)
                    check(settings.provider(settings.providers.getValue("Google Images")).request("cat").address.endsWith("q=cat&tbm=isch"))
                    check(settings.provider(settings.providers.getValue("DuckDuckGo")).request("two words").address.endsWith("two%20words"))
                    model.updatePrivateSession(true)
                    model.updateJavaScript(false)
                    model.updateDomStorage(false)
                    model.updateAcceptCookies(true)
                    model.updateAcceptThirdPartyCookies(false)
                    model.newTab()
                    val first = model.activeTabId
                    val stack = model.moveTabToNewStack(first)
                    model.newTabInStack(stack)
                    check(model.activeTabId != first && model.tabs.all { it.stackId == stack && it.isPrivate })
                    val views = model.tabs.map { model.engine.webViewForTab(it.id)!! }
                    check(views.none { it.settings.javaScriptEnabled || it.settings.domStorageEnabled })
                    check(CookieManager.getInstance().acceptCookie())
                    phoneControlViewChecks(model)
                    model.updateAcceptThirdPartyCookies(true)
                    check(views.all { CookieManager.getInstance().acceptThirdPartyCookies(it) })
                    model.updateJavaScript(true)
                    val mobile = views.first().settings.userAgentString
                    model.updateDesktopMode(true)
                    check(views.all { it.settings.userAgentString != mobile })
                    model.updateDesktopMode(false)
                    check(views.all { it.settings.userAgentString == mobile })
                    model.openInSplit(first)
                    model.closeTab(first)
                    check(model.splitTabId == 0 && !model.canReopenClosedTab)
                    settings.blockerExceptions=""
                    settings.starterFilters=true
                    settings.filterLog=true
                    settings.ignoreGeneric=false
                    settings.cosmeticFilters=true
                    settings.filterRules=""
                    FilterLists.persist(settings,listOf(fixture))
                    model.engine.updateViews()
                    model.updateContentBlocking(true)
                    settings.darkEnabled = false
                    settings.darkOverrides = "{}"
                    settings.darkOptions = AppearancePolicy.defaults
                    settings.autoScripts = false
                    settings.github = true
                    settings.comicStyle = true
                    model.engine.onLoadFinished = { _, _ -> loaded.countDown() }
                    model.engine.loadHtml("""
                        <html><head></head><body><div data-testid="directory-content"></div>
                        <div><span data-testid="latest-commit-details"></span></div>
                        <div class="fixturebox">site ad</div><div class="genericfixture">generic ad</div>
                        <img src="https://test.doubleclick.net/gribble-filter-probe.png">
                        </body></html>
                    """, model.activeTabId, "https://github.com/fixture/test")
                }
                check(loaded.await(60, TimeUnit.SECONDS)) { "Page did not finish" }
                ui {
                    engine[0]!!.devToolsEval(2, "!!document.getElementById('gribble-comic') && !!document.querySelector('[data-gribble-repository-file-list]')") {
                        value = it
                        evaluated.countDown()
                    }
                }
                check(evaluated.await(20, TimeUnit.SECONDS) && value == "true") { "GitHub control missing: $value" }
                val settings = browser.settings
                val filter = org.gribble.browser.engine.GribbleFilter
                check(filter.count.get()==0 && filter.snapshot().isEmpty()) { "Private request leaked into diagnostics" }
                val entries = FilterLists.catalog(app)
                check(entries.size > 100 && entries.any { it.title=="EasyList" })
                check(entries.flatMap { it.urls }.all { it.startsWith("https://") })
                check(runCatching { FilterLists.read("<html>bad response</html>".byteInputStream()) }.isFailure)
                check(runCatching { FilterLists.read(ByteArray(8*1024*1024+1).inputStream()) }.isFailure)
                fun matches(host: String,privateTab: Boolean=false) = filter.blocked(
                    android.net.Uri.parse("https://$host/widget.js?private_token=secret"),
                    "https://test.invalid/hidden","script","GET",privateTab)
                val dynamic = DynamicRules("""
                    * * * block
                    * * 3p block
                    * * 1p-script allow
                    example.com * 3p-script noop
                    example.com ads.test * allow
                """.trimIndent()) { settings.publicSuffixes }
                check(dynamic.decide("example.com","cdn.other.test","script")=="noop")
                check(dynamic.decide("example.com","ads.test","image")=="allow")
                check(dynamic.decide("a.example.co.uk","b.example.co.uk","script")=="allow")
                check(dynamic.decide("a.github.io","b.github.io","script")=="block")
                check(dynamic.decide("192.0.2.1","192.0.2.2","script")=="block")
                check(runCatching { DynamicRules("* ads.test image block") { emptySet() } }.isFailure)
                ui {
                    settings.dynamicRules = "test.invalid fixture.invalid * allow\ntest.invalid forced.invalid * block"
                    browser.engine.updateViews()
                }
                check(!matches("fixture.invalid") && matches("forced.invalid"))
                ui {
                    settings.dynamicRules = ""
                    filter.clear()
                    browser.engine.updateViews()
                }
                check(matches("fixture.invalid",true) && filter.snapshot().isEmpty())
                check(matches("fixture.invalid"))
                check(filter.snapshot().single().destination=="fixture.invalid")
                check(!filter.snapshot().toString().contains("secret"))
                ui { settings.blockerExceptions="test.invalid"; browser.engine.updateViews() }
                check(!matches("fixture.invalid") && filter.snapshot().first().decision=="Exempt")
                ui { settings.blockerExceptions=""; browser.engine.updateViews() }
                for (domain in listOf("connect.facebook.net","platform.twitter.com","platform.linkedin.com")) {
                    ui {
                        settings.blockFacebook = domain.contains("facebook")
                        settings.blockTwitter = domain.contains("twitter")
                        settings.blockLinkedIn = domain.contains("linkedin")
                        browser.engine.updateViews()
                    }
                    check(matches(domain))
                    check(!matches("control.invalid"))
                }
                colorChecks(app)
                backgroundChecks(app)
                val data = AppearancePolicy.data(app)
                check(data.getJSONObject("schemes").getJSONObject("dark").length() > 1)
                fun expect(expression: String) {
                    repeat(45) {
                        val latch = CountDownLatch(1)
                        ui { browser.engine.devToolsEval(2,expression) { value = it; latch.countDown() } }
                        check(latch.await(15,TimeUnit.SECONDS))
                        if (value == "true") return
                        Thread.sleep(120)
                    }
                    error("$expression returned $value: ${browser.engine.consoleSnapshot().takeLast(4).toString().take(500)}")
                }
                val siteHidden = "getComputedStyle(document.querySelector('.fixturebox')).display === 'none'"
                val genericHidden = "getComputedStyle(document.querySelector('.genericfixture')).display === 'none'"
                expect("$siteHidden && $genericHidden")
                liveCosmeticChecks(browser,::expect,::ui)
                ui { settings.ignoreGeneric=true; browser.engine.updateViews() }
                expect("$siteHidden && !($genericHidden)")
                ui { settings.blockerExceptions="github.com"; browser.engine.updateViews() }
                expect("!($siteHidden)")
                ui {
                    settings.blockerExceptions=""
                    settings.ignoreGeneric=false
                    settings.starterFilters=false
                    FilterLists.persist(settings,listOf(fixture.copy(enabled=false)))
                    browser.engine.updateViews()
                }
                check(!matches("fixture.invalid") && !matches("doubleclick.net"))
                ui {
                    settings.starterFilters=true
                    settings.subscriptions="[]"
                    settings.filterLog=false
                    browser.engine.updateViews()
                }
                check(matches("doubleclick.net") && filter.snapshot().isEmpty())
                val options = JSONObject(AppearancePolicy.defaults).put("detectDarkTheme",false)
                for (name in listOf("dynamicTheme","staticTheme","cssFilter","svgFilter")) {
                    options.getJSONObject("theme").put("engine",name).put("useBrowserBackground",false)
                    ui {
                        settings.darkOptions = options.toString()
                        settings.darkEnabled = true
                        browser.engine.refreshAppearance()
                    }
                    val policy = AppearancePolicy.evaluate(app,settings,"https://github.com/fixture/test")
                    check(policy.getBoolean("enabled")) { policy.toString().take(400) }
                    expect("document.documentElement.dataset.gribbleEngine === '$name'")
                    if (name == "dynamicTheme") expect("!!document.querySelector('.darkreader')")
                    if (name == "svgFilter") expect("!!document.querySelector('svg filter')")
                }
                profileChecks(options) { profile, expected ->
                    ui {
                        settings.darkOptions=profile.toString()
                        browser.engine.refreshAppearance()
                    }
                    check(AppearancePolicy.evaluate(app,settings,"https://github.com/fixture/test").getString("engine")==expected)
                    expect("document.documentElement.dataset.gribbleEngine === '$expected'")
                }
                ui {
                    settings.darkOverrides = JSONObject().put("github.com",false).toString()
                    browser.engine.refreshAppearance()
                }
                expect("!document.documentElement.dataset.gribbleEngine && !document.querySelector('svg filter,.darkreader')")
                ui {
                    // Dots follows the theme switch. WebsiteSceneChecks covers independent Emoji Drift.
                    settings.background=org.gribble.browser.data.previewPattern(settings.background,"dots")
                    options.getJSONObject("theme").put("engine","dynamicTheme").put("useBrowserBackground",true)
                    settings.darkOptions = options.toString()
                    settings.darkOverrides = "{}"
                    browser.engine.refreshAppearance()
                }
                fun awaitBackdrop(enabled: Boolean) {
                    repeat(60) {
                        var ready = false
                        ui {
                            val current = browser.engine.backdrop(2)
                            ready = if (enabled) current?.dark == true else current == null
                        }
                        if (ready) return
                        Thread.sleep(100)
                    }
                    error("Timed out waiting for background enabled=$enabled")
                }
                expect("!globalThis.gribbleScene && getComputedStyle(document.documentElement).backgroundColor === 'rgba(0, 0, 0, 0)'")
                awaitBackdrop(true)
                ui {
                    settings.darkOptions=websitePatternOptions(settings.darkOptions,false)
                    browser.engine.refreshAppearance()
                }
                expect("!globalThis.gribbleScene && document.documentElement.dataset.gribbleEngine === 'dynamicTheme' && getComputedStyle(document.documentElement).backgroundColor !== 'rgba(0, 0, 0, 0)'")
                awaitBackdrop(false)
                ui {
                    settings.darkOptions=websitePatternOptions(settings.darkOptions,true)
                    browser.engine.refreshAppearance()
                }
                expect("!globalThis.gribbleScene && getComputedStyle(document.documentElement).backgroundColor === 'rgba(0, 0, 0, 0)'")
                awaitBackdrop(true)
                // Exercise the catalog in a test fixture only. Ordinary websites never get this script.
                expect("(()=>{"+org.gribble.browser.engine.SceneAssets.read(app,"scene.js")+";return "+sceneCatalogCheck(app)+"})()")
                ui { browser.updateForceDark(false) }
                expect("!document.querySelector('html > div[aria-hidden],.darkreader')")
                awaitBackdrop(false)
                expect("document.documentElement.classList.add('dark') === undefined")
                ui {
                    options.put("detectDarkTheme",true)
                    settings.darkOptions = options.toString()
                    browser.updateForceDark(true)
                }
                check(AppearancePolicy.evaluate(app,settings,"https://fixture.invalid/").getBoolean("shouldDetectDarkTheme"))
                expect("gribblePaint({enabled:true,shouldDetectDarkTheme:true,detectorHints:[]},null,null) === undefined && !document.documentElement.dataset.gribbleEngine")
                ui { browser.updateForceDark(false) }
                val outgoing = AppearancePolicy.request("export", JSONObject().put("options",options)
                    .put("enabled",true).put("siteOverrides",JSONObject().put("example.com",false)))
                val restored = AppearancePolicy.request("import",JSONObject().put("text",outgoing.getString("text")))
                check(!restored.getJSONObject("siteOverrides").getBoolean("example.com"))
                check(restored.getJSONObject("options").getJSONObject("theme").getBoolean("useBrowserBackground"))
                options.getJSONObject("automation").put("enabled",true).put("mode","time")
                for ((time,active) in listOf(1200 to true,720 to false)) {
                    val clock = AppearancePolicy.clock(app,options).put("localMinutes",time)
                    check(AppearancePolicy.request("automation",clock).getBoolean("active") == active)
                }
                ui {
                    settings.commandOrder = "Theme,Back"
                    settings.hiddenCommands = "Close tab"
                    check(settings.visibleCommands(listOf("Back","Theme","Close tab")) == listOf("Theme","Back"))
                    settings.backgroundLinks = true
                    browser.openLink("https://example.invalid/",false,0)
                    check(browser.activeTabId == 2)
                    browser.closeTab(browser.tabs.last().id)
                    browser.newTab("",false)
                    val regular = browser.activeTabId
                    browser.engine.loadHtml("""<p>awake</p><img src="https://test.doubleclick.net/regular.png">""",regular,"https://example.invalid/")
                    settings.startup = "restore"
                    browser.saveSession()
                    check(!settings.savedSession.contains("github.com"))
                    browser.newTab("",false)
                }
                val regular = browser.tabs[1].id
                repeat(120) {
                    if (browser.tabs.first { it.id == regular }.isLoading) Thread.sleep(100)
                }
                repeat(150) { if (filter.count.get()==0) Thread.sleep(100) }
                check(filter.count.get()>0) { "No regular request intercepted" }
                discardChecks(browser,regular,::ui)
                ui {
                    browser.openInSplit(regular)
                    check(browser.discardInactive(0) == 0)
                    browser.closeSplit()
                    check(browser.discardInactive(0) == 1)
                    check(browser.engine.webViewForTab(regular) == null)
                    check(browser.tabs.single { it.id == regular }.sleeping)
                    browser.selectTab(regular)
                    check(!browser.tabs.single { it.id == regular }.sleeping)
                    check(browser.engine.webViewForTab(regular) != null)
                    browser.closeTab(regular)
                    check(browser.engine.newTab("https://example.invalid/",false,true))
                    val sleeping = browser.tabs.last().id
                    check(browser.engine.webViewForTab(sleeping) == null && browser.tabs.last().sleeping)
                    browser.closeTab(sleeping)
                    check(browser.tabs.none { it.id == sleeping })
                    visitChecks(app)
                    dashboardChecks(browser)
                    dashboardTransferChecks(browser)
                    stripChecks()
                    tabChecks(app)
                    tileSessionChecks(app)
                    searchChecks(app)
                    imageSearchChecks(app)
                    futureTabControlChecks(browser)
                }
                store.edit().putString("startup","home").commit()
                val foreground=startActivitySync(android.content.Intent(app,MainActivity::class.java)
                    .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK))
                try {
                    tabAudioChecks(app,::ui)
                    navigationAppearanceChecks(foreground,::ui)
                } finally {
                    ui { foreground.finish() }
                    waitForIdleSync()
                }
                privacyChecks(::ui)
                darkTransferChecks(app)
                siteAppearanceChecks(app,::ui)
                elementChecks(app,::ui)
                desktopAppearanceChecks(app)
                desktopBlockingChecks(org.gribble.browser.data.UserSettings(app), fixture)
                privacyBridgeChecks(app,::ui)
            } finally {
                ui { engine[0]?.close() }
                library.edit().putString("history",originalHistory).putLong("nextId",originalNextId).commit()
                fixture.file(app.filesDir.resolve("filters")).delete()
                val edit = store.edit().clear()
                old.forEach { (k, v) -> when (v) {
                    is String -> edit.putString(k, v)
                    is Boolean -> edit.putBoolean(k, v)
                } }
                edit.commit()
            }
        }
        result.putString("stream", checks.exceptionOrNull()?.stackTraceToString() ?: "PASS browser checks")
        finish(if (checks.isSuccess) Activity.RESULT_OK else Activity.RESULT_CANCELED, result)
    }
}
