package org.gribble.browser

import org.gribble.browser.model.BrowserModel

internal fun liveCosmeticChecks(browser: BrowserModel, expect: (String) -> Unit, ui: (() -> Unit) -> Unit) {
    fun hide(selector: String) = "getComputedStyle(document.querySelector('$selector')).display === 'none'"
    val late = hide(".gribblelate")
    val changed = hide(".gribblechanged")
    val id = hide("#gribblelateid")
    val all = "$late && $changed && $id && ${hide(".genericfixture")} && ${hide(".fixturebox")}"
    expect("""(() => {
        const root = document.createElement('section');
        root.innerHTML = '<div><div class="gribblelate">late</div></div><article>changed</article><footer>id</footer>';
        document.body.append(root);
        return true;
    })()""")
    expect(late)
    expect("(document.querySelector('section article').className = 'gribblechanged', true)")
    expect("$late && $changed")
    expect("(document.querySelector('section footer').id = 'gribblelateid', true)")
    expect(all)
    fun update(block: org.gribble.browser.data.UserSettings.() -> Unit) = ui {
        browser.settings.block()
        browser.engine.updateViews()
    }
    update { cosmeticFilters=false }
    expect("!globalThis.gribbleCosmetics && !($late) && !($changed) && !($id)")
    update { cosmeticFilters=true }
    expect(all)
    update { blockerExceptions="github.com" }
    expect("!globalThis.gribbleCosmetics && !($late) && !(${hide(".fixturebox")})")
    update { blockerExceptions="" }
    expect(all)
    check(browser.engine.consoleSnapshot().none { it.toString().contains("gribble-cosmetic-") })
}
