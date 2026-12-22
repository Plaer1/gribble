package org.gribble.browser.ui.shared

import org.gribble.browser.uiText
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.*
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.LifecycleResumeEffect
import kotlinx.coroutines.delay
import org.gribble.browser.data.*
import org.gribble.browser.design.Design
import org.gribble.browser.model.BrowserModel

@Composable
internal fun SearchButton(model: BrowserModel) {
    if (!model.settings.toolbarSearch || !model.settings.searchAsButton) return
    IconButton(onClick={model.searchExpanded=!model.searchExpanded}) {
        Icon(if (model.searchExpanded) Icons.Default.Close else Icons.Default.Search,
            if (model.searchExpanded) uiText("Hide search field") else uiText("Show search field"),tint=Design.chrome().icon)
    }
}

@Composable
internal fun SearchTools(model: BrowserModel) {
    val prefs=model.settings
    val focus=LocalFocusManager.current
    if (model.isEditingAddress && model.typedAddress) {
        SuggestionsList(model,model.addressFieldText,true,null) {
            focus.clearFocus()
            model.addressFocus(false)
        }
    }
    if (prefs.toolbarSearch && (!prefs.searchAsButton || model.searchExpanded)) {
        Box(Modifier.fillMaxWidth().background(Design.chrome().toolbar).padding(horizontal=12.dp,vertical=4.dp)) {
            SearchField(model,false)
        }
    }
}

@Composable
internal fun SearchField(model: BrowserModel,dashboard: Boolean) {
    val prefs=model.settings
    val privateTab=model.activeTab?.isPrivate ?: model.privateSession
    val c=Design.chrome()
    val focus=LocalFocusManager.current
    val requester=remember { FocusRequester() }
    var menu by remember { mutableStateOf(false) }
    var focused by remember { mutableStateOf(false) }
    var changed by remember(model.activeTabId) { mutableStateOf(false) }
    var input by remember(model.activeTabId,privateTab) {
        mutableStateOf(if (!privateTab && prefs.retainQuery) model.retainedSearch else "")
    }
    var chosen by remember(model.activeTabId,prefs.searchCatalog) { mutableStateOf<Provider?>(null) }
    val selected=chosen ?: prefs.selectedSearchProvider(privateTab)
    val button=!dashboard && prefs.searchAsButton
    if (button) {
        LaunchedEffect(Unit) { requester.requestFocus() }
        BackHandler { model.searchExpanded=false }
    }
    fun finish() {
        changed=false
        if (!prefs.retainQuery || privateTab) input=""
        chosen=null
        focus.clearFocus()
        if (button) model.searchExpanded=false
    }
    fun submit() {
        if (model.submitQuery(input,choice=chosen)) finish()
    }
    Column(Modifier.fillMaxWidth().background(c.toolbar,RoundedCornerShape(Design.corner(14.dp)))) {
        OutlinedTextField(input,{input=it;changed=true},Modifier.fillMaxWidth().focusRequester(requester)
            .onFocusChanged { focused=it.isFocused; if (!focused) changed=false },
            singleLine=true,shape=RoundedCornerShape(Design.corner(14.dp)),
            keyboardOptions=KeyboardOptions(imeAction=ImeAction.Search),
            keyboardActions=KeyboardActions(onSearch={submit()}),
            placeholder={Text(selected?.let { uiText("Search %1", it.name) } ?: uiText("Choose an engine"),maxLines=1,overflow=TextOverflow.Ellipsis,color=c.muted)},
            leadingIcon={
                Box {
                    TextButton(onClick={menu=true},contentPadding=PaddingValues(4.dp)) {
                        if (prefs.showEngineIcon) Icon(Icons.Default.TravelExplore,uiText("Choose engine"),Modifier.size(20.dp),tint=c.accent)
                        else Text("@",color=c.accent)
                        Icon(Icons.Default.ArrowDropDown,uiText("Choose search engine"),tint=c.accent)
                    }
                    DropdownMenu(menu,{menu=false}) {
                        prefs.allProviders().forEach { provider ->
                            DropdownMenuItem(text={
                                Text((if (provider.key==selected?.key) "✓ " else "")+provider.name+
                                    if (prefs.showNickname) " · @${provider.nickname}" else "")
                            },onClick={
                                chosen=provider
                                menu=false
                                requester.requestFocus()
                            })
                        }
                    }
                }
            },
            trailingIcon={ IconButton(onClick=::submit,enabled=input.isNotBlank()) {
                Icon(Icons.Default.Search,selected?.let { uiText("Search with %1", it.name) } ?: uiText("Search by nickname"),tint=if(input.isBlank()) c.muted else c.accent)
            }})
        if (focused && changed) SuggestionsList(model,input,false,chosen,::finish)
    }
}

@Composable
private fun SuggestionsList(model: BrowserModel,input: String,address: Boolean,choice: Provider?,done: () -> Unit) {
    val prefs=model.settings
    val c=Design.chrome()
    var resumed by remember { mutableStateOf(false) }
    LifecycleResumeEffect(Unit) {
        resumed=true
        onPauseOrDispose { resumed=false }
    }
    if (!resumed || input.isBlank() || model.showMenu || model.showTabsSheet || model.tabControls.cycle.isNotEmpty()) return
    val local=model.localMatches(input,address)
    val request=prefs.completion(input,model.activeTab?.isPrivate ?: model.privateSession,address,choice)
    var remote by remember(request,model.activeTabId) { mutableStateOf(emptyList<String>()) }
    LaunchedEffect(request,model.activeTabId) {
        if (request!=null) {
            delay(250)
            remote=Suggestions.fetch(request)
        }
    }
    val alias=input.trimStart()
    val shortcuts=if (alias.startsWith("@") && alias.none(Char::isWhitespace)) {
        val prefix=alias.drop(1).lowercase()
        prefs.allProviders().filter { it.nickname.startsWith(prefix) }.take(3)
    } else emptyList()
    if (local.isEmpty() && remote.isEmpty() && shortcuts.isEmpty()) return
    @Composable fun row(title: String,detail: String,action: () -> Unit) {
        Row(Modifier.fillMaxWidth().clickable(onClick=action).heightIn(min=50.dp)
            .padding(horizontal=16.dp,vertical=5.dp),verticalAlignment=Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text(title,maxLines=1,overflow=TextOverflow.Ellipsis,style=Design.Font.body,color=c.text)
                Text(detail,maxLines=1,overflow=TextOverflow.Ellipsis,style=Design.Font.caption,color=c.muted)
            }
            Icon(Icons.Default.NorthWest,null,Modifier.size(16.dp),tint=c.accent)
        }
    }
    Column(Modifier.fillMaxWidth().heightIn(max=168.dp).background(c.toolbar).verticalScroll(rememberScrollState())) {
        local.forEach { item ->
            row(item.title,item.detail) {
                done()
                if (item.tab!=null) model.selectTab(item.tab)
                else if (item.url!=null) model.openUrl(item.url)
            }
        }
        if (address) shortcuts.forEach { provider ->
            row(provider.name,if(prefs.showNickname) "@${provider.nickname}" else uiText("Use this engine")) {
                model.addressFieldText="@${provider.nickname} "
            }
        }
        if (request!=null) remote.forEach { value ->
            row(value,request.engine.name + if (prefs.showNickname) " · @${request.engine.nickname}" else "") {
                if (model.submitQuery(value,choice=request.engine,literal=true)) done()
            }
        }
    }
}
