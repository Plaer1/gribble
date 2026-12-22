package org.gribble.browser.ui.pages

import org.gribble.browser.uiText
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import org.gribble.browser.englishStringResource as stringResource
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.repeatOnLifecycle
import kotlinx.coroutines.delay
import org.gribble.browser.R
import org.gribble.browser.design.Design
import org.gribble.browser.engine.TaskReport
import org.gribble.browser.engine.TaskSampler
import org.gribble.browser.model.BrowserModel

@Composable
fun TaskManagerPage(model: BrowserModel) {
    val chrome = Design.chrome()
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    val native = model.engine.regularNativeTabs.filter { it.surface != null || it.problem.isNotBlank() }
    val surfaces = native.filter { it.ready }.mapNotNull { it.surface }
    var report by remember(surfaces) { mutableStateOf<TaskReport?>(null) }
    LaunchedEffect(lifecycle,surfaces) {
        lifecycle.repeatOnLifecycle(Lifecycle.State.RESUMED) {
            val sampler = TaskSampler()
            while (true) {
                report = sampler.sampleAll(surfaces)
                delay(2000)
            }
        }
    }
    PageScaffold(stringResource(R.string.task_manager_title),{ model.closePage() },model) {
        LazyColumn(Modifier.fillMaxSize().background(chrome.page),contentPadding=PaddingValues(16.dp)) {
            item {
                Text(uiText("Processes"),style=Design.Font.title,color=chrome.text)
                Text(uiText("Resident memory includes shared pages. CPU is per core and updates every two seconds."),
                    style=Design.Font.caption,color=chrome.muted,modifier=Modifier.padding(vertical=8.dp))
                ProcessRow(uiText("Process"),uiText("Memory"),uiText("CPU"))
            }
            items(report?.processes.orEmpty(),key={ "process-${it.pid}" }) { task ->
                ProcessRow(task.name,task.residentMiB?.let { uiText("%1 MiB", it) } ?: "—",
                    task.cpu?.let { "$it%" } ?: "—",task.pid)
            }
            item {
                val status = when {
                    report == null -> uiText("Measuring…")
                    report?.unavailable == true -> uiText("Some Gribble process data is unavailable.")
                    native.any { it.problem.isNotBlank() } -> uiText("Gribble renderer stopped.")
                    native.size > surfaces.size -> uiText("Waiting for the Gribble renderer…")
                    else -> null
                }
                if (status != null) Text(status,style=Design.Font.caption,color=chrome.muted)
                Text(uiText("Process usage excludes no-history tabs and Android-managed WebView renderers."),
                    style=Design.Font.caption,color=chrome.muted,modifier=Modifier.padding(vertical=12.dp))
                Text(uiText("Open tabs · %1 of %2 loaded", model.loadedTabCount, model.tabs.size),
                    style=Design.Font.title,color=chrome.text,modifier=Modifier.padding(vertical=8.dp))
            }
            items(model.tabs,key={ it.id }) { tab ->
                val title = if (tab.isPrivate) uiText("No-history tab") else tab.title.ifBlank { tab.url.ifBlank { uiText("New tab") } }
                val status = when {
                    tab.sleeping -> uiText("Sleeping")
                    tab.native && model.engine.nativeTabs[tab.id]?.ready != true -> if (model.engine.nativeTabs[tab.id]?.problem.isNullOrBlank()) uiText("Starting") else uiText("Stopped")
                    tab.isLoading -> uiText("Loading")
                    tab.id == model.activeTabId -> uiText("Selected")
                    else -> uiText("Background")
                }
                Row(Modifier.fillMaxWidth().padding(vertical=6.dp),verticalAlignment=Alignment.CenterVertically) {
                    Column(Modifier.weight(1f)) {
                        Text(title,style=Design.Font.body,color=chrome.text,maxLines=1,overflow=TextOverflow.Ellipsis)
                        Text((if (tab.native) uiText("Gribble") else "WebView")+" · "+status,style=Design.Font.caption,color=chrome.muted)
                    }
                    TextButton(onClick={ model.selectTab(tab.id); model.closePage() }) {
                        Text(if (tab.id == model.activeTabId) uiText("Return") else stringResource(R.string.task_manager_switch),
                            style=Design.Font.label,color=chrome.accent)
                    }
                }
                HorizontalDivider(color=chrome.separator)
            }
        }
    }
}

@Composable
private fun ProcessRow(name: String, memory: String, cpu: String, pid: Int? = null) {
    val chrome = Design.chrome()
    val style = if (pid == null) Design.Font.label else Design.Font.body
    val color = if (pid == null) chrome.muted else chrome.text
    Row(Modifier.fillMaxWidth().padding(vertical=8.dp),verticalAlignment=Alignment.CenterVertically) {
        Column(Modifier.weight(1.7f)) {
            Text(name,style=style,color=color)
            if (pid != null) Text(uiText("PID %1", pid),style=Design.Font.caption,color=chrome.muted)
        }
        Text(memory,style=style,color=color,textAlign=TextAlign.End,modifier=Modifier.weight(1f))
        Text(cpu,style=style,color=color,textAlign=TextAlign.End,modifier=Modifier.weight(.7f))
    }
    HorizontalDivider(color=chrome.separator)
}
