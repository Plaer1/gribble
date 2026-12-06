#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import runpy
import subprocess
import tempfile
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary):
    with tempfile.TemporaryDirectory(prefix="ladybird-gestures-") as directory:
        process, port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", directory)
        session = None
        try:
            session = helpers["create_session"](port)

            def command(path, body):
                status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            def script(source, *args):
                return command("execute/sync", {"script": source, "args": list(args)})

            def wait_for(expression):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const [predicate, done] = arguments;
                        const started = Date.now();
                        const poll = () => {
                            let result;
                            try { result = (new Function(`return (${predicate})`))(); }
                            catch (error) { return done({error: String(error)}); }
                            if (result) return done({result});
                            if (Date.now() - started > 15000) return done({
                                timeout: true,
                                href: location.href,
                                status: document.querySelector('#gesture-status')?.textContent,
                                applyDisabled: document.querySelector('#gesture-apply')?.disabled,
                                enabled: document.querySelector('#gesture-enabled')?.checked,
                                threshold: document.querySelector('#gesture-threshold')?.value,
                                sequence: document.querySelector("#gesture-preview-path")?.dataset.sequence,
                                mousePreview: (() => {
                                    const rect = element => {
                                        const value = element?.getBoundingClientRect();
                                        return value ? { x: value.x, y: value.y, width: value.width, height: value.height } : null;
                                    };
                                    const svg = document.querySelector("#mouse-radial-preview");
                                    return {
                                        playground: rect(document.querySelector("#mouse-playground")),
                                        menu: rect(document.querySelector("#mouse-floating-menu")),
                                        frame: rect(svg?.parentElement),
                                        svg: rect(svg),
                                        capacity: svg?.dataset.flowPageCapacity ?? null,
                                        canvasEntries: svg?.dataset.flowCanvasEntries ?? null,
                                        page: svg?.dataset.flowPageIndex ?? null,
                                        pageCount: svg?.dataset.flowPageCount ?? null,
                                        pagerHidden: document.querySelector("#radial-preview-pager")?.hidden ?? null,
                                    };
                                })(),
                            });
                            setTimeout(poll, 50);
                        };
                        poll();
                        """,
                        "args": [expression],
                    },
                )

            command("timeouts", {"script": 20000})
            command("url", {"url": "about:settings#gestures"})
            loaded = wait_for("document.querySelector('#gesture-threshold') && document.querySelector('#gesture-status').textContent === 'Gesture settings loaded.'")
            assert loaded.get("result"), f"Gesture settings did not load: {loaded}"
            catalog_loaded = wait_for("document.querySelector('#gesture-command-list [data-command-id=\"COMMAND_PAGE_BACK\"]')")
            assert catalog_loaded.get("result"), f"Native browser command catalog did not load: {catalog_loaded}"
            catalog_surface = script("""
                const search = document.querySelector('#gesture-command-search');
                const pad = document.querySelector('#gesture-record-pad');
                const resultsFor = value => {
                    search.value = value;
                    search.dispatchEvent(new Event('input', {bubbles: true}));
                    return [...document.querySelectorAll('#gesture-command-list [data-command-id]')].map(row => row.dataset.commandId);
                };
                const filtered = resultsFor('closed tab');
                const naturalMultiword = resultsFor('new tab');
                const stableId = resultsFor('COMMAND_NEW_TAB');
                search.value = '';
                search.dispatchEvent(new Event('input', {bubbles: true}));
                return {
                    filtered,
                    naturalMultiword,
                    stableId,
                    hasModeOptions: !!document.querySelector('input[name="mouse-mode"][value="combined"]'),
                    safePad: pad.getAttribute('aria-label').includes('Press Escape to cancel') && document.querySelector('#gesture-recorder-title').textContent === 'Path preview and drawing area',
                    rightButton: document.querySelector('#gesture-right-enabled').checked,
                };
            """)
            assert "COMMAND_TAB_REOPEN_RECENTLY_CLOSED" in catalog_surface["filtered"] and "COMMAND_PAGE_BACK" not in catalog_surface["filtered"], catalog_surface
            assert "COMMAND_NEW_TAB" in catalog_surface["naturalMultiword"] and "COMMAND_NEW_TAB" in catalog_surface["stableId"], catalog_surface
            assert catalog_surface["hasModeOptions"] and catalog_surface["safePad"] and catalog_surface["rightButton"] is True, catalog_surface

            add_flow = script("""
                const exportDraft = () => {
                    document.querySelector('#gesture-export').click();
                    return JSON.parse(document.querySelector('#gesture-json').value);
                };
                const before = exportDraft();
                const selectedPathIsDrawn = document.querySelector('#gesture-live-trail').getAttribute('points').length > 0;
                document.querySelector('#gesture-add-binding').click();
                const pickerOpened = document.querySelector('#gesture-command-picker').open;
                const search = document.querySelector('#gesture-command-search');
                search.value = 'closed tab';
                search.dispatchEvent(new Event('input', {bubbles: true}));
                document.querySelector('#gesture-command-list [data-command-id="COMMAND_TAB_REOPEN_RECENTLY_CLOSED"]').click();
                const recordingStarted = document.querySelector('#gesture-record-pad').dataset.armed === 'true';
                const countDuringRecord = exportDraft().bindings.length;
                document.querySelector('#gesture-record-cancel').click();
                const afterCancel = exportDraft();
                return { selectedPathIsDrawn, pickerOpened, recordingStarted, countDuringRecord,
                    cancellationRestoredDraft: JSON.stringify(before) === JSON.stringify(afterCancel) };
            """)
            assert add_flow == {"selectedPathIsDrawn": True, "pickerOpened": True, "recordingStarted": True, "countDuringRecord": 15, "cancellationRestoredDraft": True}, add_flow

            mouse_loaded = wait_for("document.querySelector('#mouse-radial-status')?.textContent === 'Mouse settings loaded.'")
            assert mouse_loaded.get("result"), f"Mouse settings did not load through the legacy route: {mouse_loaded}"
            route = script("""
                const legacyPanel = document.querySelector('#tab-mouse');
                const legacyButton = document.querySelector('#tab-button-mouse');
                const legacyVisible = getComputedStyle(legacyPanel).display !== 'none' && legacyButton.getAttribute('aria-selected') === 'true';
                location.hash = '#mouse';
                window.dispatchEvent(new Event('hashchange'));
                return { legacyVisible, canonical: document.querySelector('#tab-mouse').dataset.title === 'Mouse' };
            """)
            assert route == {"legacyVisible": True, "canonical": True}, route
            initial_preview_positioned = wait_for("""(() => {
                const scene = document.querySelector('#mouse-playground')?.getBoundingClientRect();
                const menu = document.querySelector('#mouse-floating-menu')?.getBoundingClientRect();
                const svg = document.querySelector('#mouse-radial-preview')?.getBoundingClientRect();
                return !!scene && !!menu && !!svg && menu.width > 0 && svg.width > 0
                    && Number(document.querySelector('#mouse-radial-preview').dataset.flowPageCapacity) > 0
                    && Number(document.querySelector('#mouse-radial-preview').dataset.flowCanvasEntries) > 0
                    && menu.left >= scene.left && menu.top >= scene.top
                    && menu.right <= scene.right && menu.bottom <= scene.bottom;
            })()""")
            assert initial_preview_positioned.get("result"), initial_preview_positioned

            mouse_setup = script("""
                const mode = document.querySelector('input[name="mouse-mode"][value="radial"]');
                const modeApply = document.querySelector('#mouse-mode-apply');
                const modeApplyIdCount = document.querySelectorAll('#mouse-mode-apply').length;
                const combinedMode = document.querySelector('input[name="mouse-mode"][value="combined"]');
                combinedMode.checked = true;
                combinedMode.dispatchEvent(new Event('change', {bubbles: true}));
                const combinedState = {
                    quickClickDisabled: document.querySelector('#mouse-quick-radial').disabled,
                    note: document.querySelector('#mouse-mode-note').textContent,
                };
                mode.checked = true;
                mode.dispatchEvent(new Event('change', {bubbles: true}));
                const fieldGroups = document.querySelectorAll('#mouse-radial-fields .mouse-field-group');
                const fieldIds = [...document.querySelectorAll('#mouse-radial-fields [id]')].map(element => element.id);
                const fieldsInitializedOnce = fieldGroups.length === 6
                    && document.querySelectorAll('#mouse-field-layout').length === 1
                    && new Set(fieldIds).size === fieldIds.length;
                mode.checked = true;
                mode.dispatchEvent(new Event('change', {bubbles: true}));
                const preview = document.querySelector('#mouse-radial-preview');
                const previewContext = document.querySelector('#mouse-preview-context');
                previewContext.value = 'page';
                previewContext.dispatchEvent(new Event('change', {bubbles: true}));
                const expectedHomes = ['preview-home-tabs', 'preview-home-site', 'preview-home-tools'];
                const expectedHomesWithoutNative = [
                    'preview-home-navigation', 'preview-home-tabs', 'preview-home-site', 'preview-home-tools',
                ];
                const pageNext = document.querySelector('#radial-preview-page-next');
                const pageBack = document.querySelector('#radial-preview-page-back');
                const pageStatus = document.querySelector('#radial-preview-page-status');
                const collectPreviewPageGroups = selector => {
                    while (pageBack && !pageBack.disabled) pageBack.click();
                    const pages = [];
                    for (let guard = 0; guard < 24; ++guard) {
                        pages.push([...preview.querySelectorAll(selector)]);
                        if (!pageNext || pageNext.disabled) break;
                        pageNext.click();
                    }
                    while (pageBack && !pageBack.disabled) pageBack.click();
                    return pages;
                };
                const collectPreviewPages = selector => collectPreviewPageGroups(selector).flat();
                const returnPreviewToRoot = () => {
                    const back = document.querySelector('#mouse-preview-back');
                    let levels = 0;
                    while (back && !back.disabled && levels < 10) {
                        back.click();
                        ++levels;
                    }
                    return !!back?.disabled;
                };
                const findPreviewSelector = selector => {
                    while (pageBack && !pageBack.disabled) pageBack.click();
                    for (let guard = 0; guard < 24; ++guard) {
                        const target = preview.querySelector(selector);
                        if (target) return target;
                        if (!pageNext || pageNext.disabled) break;
                        pageNext.click();
                    }
                    while (pageBack && !pageBack.disabled) pageBack.click();
                    return null;
                };
                const findAndClickPreviewItem = selector => {
                    const target = findPreviewSelector(selector);
                    if (target) {
                        target.dispatchEvent(new MouseEvent('click', {bubbles:true, cancelable:true, view:window}));
                        return true;
                    }
                    if (selector.includes('radial-preview-hit-target')) {
                        const fallbackSelector = selector.replace('.radial-preview-hit-target', '.radial-preview-item');
                        const fallback = findPreviewSelector(fallbackSelector);
                        if (fallback) {
                            fallback.dispatchEvent(new MouseEvent('click', {bubbles:true, cancelable:true, view:window}));
                            return true;
                        }
                    }
                    return false;
                };
                const previewFrame = preview.parentElement;
                const oldFrameWidth = previewFrame.style.width;
                const oldFrameHeight = previewFrame.style.height;
                const oldAnchor = document.querySelector('#mouse-preview-anchor').value;
                const anchorControl = document.querySelector('#mouse-preview-anchor');
                anchorControl.value = 'center';
                anchorControl.dispatchEvent(new Event('change', {bubbles:true}));
                previewFrame.style.width = '283px';
                previewFrame.style.height = '400px';
                window.dispatchEvent(new Event('resize'));
                const narrowViewportRect = previewFrame.getBoundingClientRect();
                const narrowPreview = document.querySelector('#mouse-radial-preview');
                const narrowCapacity = Number(narrowPreview.dataset.flowPageCapacity);
                const narrowPageCount = Number(narrowPreview.dataset.flowPageCount);
                const narrowPageGroups = collectPreviewPageGroups('.radial-preview-item');
                const narrowHomeIds = narrowPageGroups.flat().filter(item => item.dataset.previewHomeId).map(home => home.dataset.previewHomeId);
                const narrowViewBox = narrowPreview.viewBox.baseVal;
                const narrowCenterX = Number(narrowPreview.dataset.flowOriginX);
                const narrowCenterY = Number(narrowPreview.dataset.flowOriginY);
                const narrowCenterRadius = Number(narrowPreview.dataset.flowCenterRadius);
                const narrowNodeRadius = Math.max(24, Number(document.querySelector('#mouse-field-nodeSize').value)) / 2;
                const narrowExpanded = rect => ({left:rect.left-4,right:rect.right+4,top:rect.top-4,bottom:rect.bottom+4});
                const narrowIntersects = (a,b) => a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
                const narrowLabelsVisible = document.querySelector('#mouse-field-viewMode').value !== 'icons';
                const narrowCenterInBounds = narrowCenterX-narrowCenterRadius >= 0 && narrowCenterX+narrowCenterRadius <= narrowViewBox.width
                    && narrowCenterY-narrowCenterRadius >= 0 && narrowCenterY+narrowCenterRadius <= narrowViewBox.height;
                const narrowGeometrySafe = narrowCenterInBounds && narrowPageGroups.every(page => page.length > 0 && page.length <= narrowCapacity && page.every((item,index) => {
                    const x = Number(item.dataset.targetX), y = Number(item.dataset.targetY);
                    const nodeRect = {left:x-narrowNodeRadius,right:x+narrowNodeRadius,top:y-narrowNodeRadius,bottom:y+narrowNodeRadius};
                    const caption = {left:Number(item.dataset.captionLeft),right:Number(item.dataset.captionRight),top:Number(item.dataset.captionTop),bottom:Number(item.dataset.captionBottom)};
                    const centerRect = {left:narrowCenterX-narrowCenterRadius,right:narrowCenterX+narrowCenterRadius,top:narrowCenterY-narrowCenterRadius,bottom:narrowCenterY+narrowCenterRadius};
                    if (!Number.isFinite(x) || !Number.isFinite(y) || nodeRect.left < 0 || nodeRect.right > narrowViewBox.width || nodeRect.top < 0 || nodeRect.bottom > narrowViewBox.height) return false;
                    if (Math.hypot(x-narrowCenterX,y-narrowCenterY) < narrowCenterRadius+narrowNodeRadius+4) return false;
                    if (narrowLabelsVisible && (caption.left < 0 || caption.right > narrowViewBox.width || caption.top < 0 || caption.bottom > narrowViewBox.height || narrowIntersects(narrowExpanded(caption),centerRect))) return false;
                    return page.slice(index+1).every(other => {
                        const ox=Number(other.dataset.targetX), oy=Number(other.dataset.targetY);
                        const otherNode={left:ox-narrowNodeRadius,right:ox+narrowNodeRadius,top:oy-narrowNodeRadius,bottom:oy+narrowNodeRadius};
                        const otherCaption={left:Number(other.dataset.captionLeft),right:Number(other.dataset.captionRight),top:Number(other.dataset.captionTop),bottom:Number(other.dataset.captionBottom)};
                        if (Math.hypot(x-ox,y-oy)+0.01 < narrowNodeRadius*2+12) return false;
                        return !narrowLabelsVisible || (!narrowIntersects(narrowExpanded(caption),narrowExpanded(otherCaption)) && !narrowIntersects(narrowExpanded(caption),otherNode) && !narrowIntersects(narrowExpanded(otherCaption),nodeRect));
                    });
                }));
                const narrowPageSampleLabels = collectPreviewPages('.radial-preview-item.is-native-sample .radial-preview-label').map(label => label.textContent);
                const narrowPageSampleCount = narrowPageSampleLabels.length;
                const narrowRootItemCount = collectPreviewPages('.radial-preview-item').length;
                const narrowPageSamplePageCount = Number(narrowPreview.dataset.flowPageCount);
                const narrowPageSamplesReachable = narrowPageSampleCount >= 8
                    && ['Back', 'Forward', 'Reload', 'Block element', 'View page source', 'Take screenshot', 'Inspect element', 'Copy page URL'].every(label => narrowPageSampleLabels.includes(label))
                    && narrowPageGroups.flat().filter(item => item.classList.contains('is-native-sample')).every(item => !item.dataset.entryId && !item.dataset.previewHomeId);
                const narrowPagerReachable = narrowViewportRect.width === 283 && narrowViewportRect.height === 400
                    && narrowCapacity > 0 && narrowCapacity <= Number(document.querySelector('#mouse-field-itemsPerRing').value) * 3
                    && narrowPageCount === Math.ceil(narrowRootItemCount / narrowCapacity)
                    && narrowPageSamplePageCount === narrowPageCount
                    && JSON.stringify(narrowHomeIds) === JSON.stringify(expectedHomes) && narrowGeometrySafe && narrowPageSamplesReachable;
                previewFrame.style.width = oldFrameWidth;
                previewFrame.style.height = oldFrameHeight;
                anchorControl.value = oldAnchor;
                anchorControl.dispatchEvent(new Event('change', {bubbles:true}));
                window.dispatchEvent(new Event('resize'));
                const rootItems = collectPreviewPages('.radial-preview-item');
                const rootHomes = rootItems.filter(item => item.dataset.previewHomeId);
                const homeIds = rootHomes.map(home => home.dataset.previewHomeId);
                const rootNativeSamples = rootItems.filter(item => item.classList.contains('is-native-sample'));
                const rootSampleLabels = rootNativeSamples.map(item => item.querySelector('.radial-preview-label')?.textContent || '');
                const homeOrderIsStable = JSON.stringify(homeIds) === JSON.stringify(expectedHomes);
                const expectedHomeIcons = ['new-tab.svg', 'page-toggle-force-dark.svg', 'open-settings.svg'];
                const homeIconsMatchNativeDescriptors = JSON.stringify(rootHomes.map(home => home.querySelector('image')?.getAttribute('href')?.split('/').pop())) === JSON.stringify(expectedHomeIcons);
                const homeDisabledById = Object.fromEntries(rootHomes.map(home => [home.dataset.previewHomeId, home.getAttribute('aria-disabled') === 'true']));
                const allHomesReachable = homeIds.length === expectedHomes.length && expectedHomes.every(id => homeIds.includes(id));
                const pageHomeIsEnabled = rootSampleLabels.includes('Copy page URL') && rootSampleLabels.includes('View page source');
                const pageContextHomeIsEmpty = !homeIds.includes('preview-home-context');
                const emptyShortcutsHomeIsDisabled = !homeIds.includes('preview-home-shortcuts');
                const expectedRootPages = Math.ceil(rootItems.length / Number(document.querySelector('#mouse-radial-preview').dataset.flowPageCapacity));
                const pagerMakesAllHomesReachable = Number(document.querySelector('#mouse-radial-preview').dataset.flowPageCount) === expectedRootPages
                    && Number(document.querySelector('#mouse-radial-preview').dataset.flowTotalEntries) === rootItems.length
                    && pageStatus?.textContent.includes('of');
                function clickHome(id) {
                    const home = findPreviewSelector(`.radial-preview-item[data-preview-home-id="${id}"]`);
                    if (!home) return false;
                    const target = preview.querySelector(`.radial-preview-hit-target[data-preview-home-id="${id}"]`) || home;
                    target.dispatchEvent(new MouseEvent('click', {bubbles:true, cancelable:true, view:window}));
                    return true;
                }
                const nativeSamplesAreRootReadOnly = rootNativeSamples.length >= 8
                    && rootNativeSamples.every(item => !item.dataset.entryId && !item.dataset.previewHomeId)
                    && ['Back', 'Forward', 'Reload', 'Copy page URL'].every(label => rootSampleLabels.includes(label));
                const navigationAliasRowsRemainEditable = ['default-back', 'default-reload'].every(id => !!document.querySelector(`#mouse-entry-tree [data-entry-id="${id}"]`));
                const nativeAliasDeduplicatedAtRoot = rootSampleLabels.filter(label => label === 'Reload').length === 1
                    && rootSampleLabels.filter(label => label === 'Back').length === 1
                    && !rootItems.some(item => item.dataset.entryId === 'default-reload' || item.dataset.entryId === 'default-back')
                    && navigationAliasRowsRemainEditable;
                const aliasesInHome = { navigation: ['default-back', 'default-reload'] };
                const checkHomeAlias = (homeId, key, expectedId) => {
                    document.querySelector('#mouse-preview-back').click();
                    clickHome(homeId);
                    aliasesInHome[key] = [...preview.querySelectorAll('.radial-preview-item[data-entry-id]')].map(entry => entry.dataset.entryId);
                    return aliasesInHome[key].includes(expectedId);
                };
                previewContext.value = 'link';
                previewContext.dispatchEvent(new Event('change', {bubbles: true}));
                const navigationAliasHome = checkHomeAlias('preview-home-navigation', 'navigation', 'default-reload');
                const tabAliasHome = checkHomeAlias('preview-home-tabs', 'tabs', 'default-new-tab');
                const siteAliasHome = checkHomeAlias('preview-home-site', 'site', 'default-block-site');
                const toolsAliasHome = checkHomeAlias('preview-home-tools', 'tools', 'default-settings');
                document.querySelector('#mouse-preview-back').click();
                previewContext.value = 'page';
                previewContext.dispatchEvent(new Event('change', {bubbles: true}));
                const pageLabels = collectPreviewPages('.radial-preview-item.is-native-sample .radial-preview-label').map(label => label.textContent);
                const pageSampleAriaLabels = collectPreviewPages('.radial-preview-item.is-native-sample').map(item => item.getAttribute('aria-label') || '');
                const pageHomeSamplesAreReadOnly = ['Copy page URL', 'Take screenshot', 'Report website issue', 'View page source'].every(text => pageLabels.includes(text))
                    && pageSampleAriaLabels.every(label => !label.endsWith(', unavailable'))
                    && collectPreviewPages('.radial-preview-hit-target[data-entry-id]').length === 0;
                const includeNative = document.querySelector('#mouse-field-includeChromeMenus');
                includeNative.checked = false;
                includeNative.dispatchEvent(new Event('change', {bubbles: true}));
                const homesWhenNativeOff = collectPreviewPages('.radial-preview-item[data-preview-home-id]').map(home => home.dataset.previewHomeId);
                const samplesWhenNativeOff = collectPreviewPages('.radial-preview-item.is-native-sample').length;
                const noNativeSamplesWhenDisabled = samplesWhenNativeOff === 0
                    && JSON.stringify(homesWhenNativeOff) === JSON.stringify(expectedHomesWithoutNative)
                    && !homesWhenNativeOff.includes('preview-home-context') && !homesWhenNativeOff.includes('preview-home-page');
                clickHome('preview-home-navigation');
                const savedAliasesRemainWhenNativeMenuIsOff = ['default-back', 'default-reload'].every(id => collectPreviewPages('.radial-preview-item[data-entry-id]').some(entry => entry.dataset.entryId === id))
                    && collectPreviewPages('.radial-preview-item.is-native-sample').length === 0;
                document.querySelector('#mouse-preview-back').click();
                includeNative.checked = true;
                includeNative.dispatchEvent(new Event('change', {bubbles: true}));
                document.querySelector('#mouse-export').click();
                const originalConfiguration = JSON.parse(document.querySelector('#mouse-json').value);
                const originalReloadAliasCount = originalConfiguration.radial.entries.filter(entry => entry.command === 'COMMAND_PAGE_REFRESH').length;
                const changedAliasConfiguration = JSON.parse(JSON.stringify(originalConfiguration));
                const changedReloadAlias = changedAliasConfiguration.radial.entries.find(entry => entry.id === 'default-reload');
                changedReloadAlias.kind = 'url';
                changedReloadAlias.command = '';
                changedReloadAlias.url = 'https://example.com/';
                document.querySelector('#mouse-json').value = JSON.stringify(changedAliasConfiguration);
                document.querySelector('#mouse-import').click();
                const navigationAfterAliasEdit = collectPreviewPages('.radial-preview-item[data-entry-id]');
                const changedAliasMovedToShortcuts = !navigationAfterAliasEdit.some(entry => entry.dataset.entryId === 'default-reload');
                document.querySelector('#mouse-preview-back').click();
                const nativeReloadAfterAliasEdit = collectPreviewPages('.radial-preview-item.is-native-sample .radial-preview-label').map(label => label.textContent);
                const changedAliasKeepsNativeReloadAtRoot = nativeReloadAfterAliasEdit.some(label => label === 'Reload');
                clickHome('preview-home-shortcuts');
                document.querySelector('#mouse-export').click();
                const changedAliasExport = JSON.parse(document.querySelector('#mouse-json').value).radial.entries.find(entry => entry.id === 'default-reload');
                const shortcutsAfterAliasEdit = collectPreviewPages('.radial-preview-item[data-entry-id]');
                const changedAliasPreservedInShortcuts = shortcutsAfterAliasEdit
                    .some(entry => entry.dataset.entryId === 'default-reload' && entry.querySelector('image')?.getAttribute('href') === 'resource://ladybird/icons/commands/external-link.svg')
                    && changedAliasExport?.kind === 'url' && changedAliasExport.url === 'https://example.com/';
                const withoutNativeFallbacks = JSON.parse(JSON.stringify(originalConfiguration));
                withoutNativeFallbacks.radial.entries = withoutNativeFallbacks.radial.entries.filter(entry => !['default-new-tab', 'default-block-site', 'default-settings'].includes(entry.id));
                document.querySelector('#mouse-json').value = JSON.stringify(withoutNativeFallbacks);
                document.querySelector('#mouse-import').click();
                const removedRootHomes = collectPreviewPages('.radial-preview-item[data-preview-home-id]').map(home => home.dataset.previewHomeId);
                const removedRootNativeLabels = collectPreviewPages('.radial-preview-item.is-native-sample .radial-preview-label').map(label => label.textContent);
                const removedNewTabHasNoFabricatedAction = !removedRootHomes.includes('preview-home-tabs')
                    && !removedRootNativeLabels.includes('New tab')
                    && !JSON.stringify(withoutNativeFallbacks.radial.entries).includes('COMMAND_NEW_TAB');
                const siteLabels = removedRootNativeLabels;
                const siteControlsAreDistinctSamples = siteLabels.some(label => label.includes('Block element'))
                    && siteLabels.some(label => label.startsWith('Temporarily hide'))
                    && !siteLabels.some(label => label.includes('Toggle site adblock'));
                const toolLabels = removedRootNativeLabels;
                const removedSettingsHasNoFakeFallback = !removedRootHomes.includes('preview-home-tools')
                    && !toolLabels.some(label => label.includes('Settings'));
                document.querySelector('#mouse-json').value = JSON.stringify(originalConfiguration);
                document.querySelector('#mouse-import').click();
                clickHome('preview-home-navigation');
                const quickToggle = document.querySelector('#mouse-quick-radial');
                const viewMode = document.querySelector('#mouse-field-viewMode');
                const connections = document.querySelector('#mouse-field-showConnections');
                const initialViewMode = viewMode.value;
                connections.checked = true;
                connections.dispatchEvent(new Event('change', {bubbles: true}));
                const labeledPreview = document.querySelector('#mouse-radial-preview');
                const labeledLayout = {
                    width: labeledPreview.clientWidth,
                    height: labeledPreview.clientHeight,
                    capacity: Number(labeledPreview.dataset.flowPageCapacity),
                    targetCount: labeledPreview.querySelectorAll('.radial-preview-item').length,
                    connectionCount: labeledPreview.querySelectorAll('.radial-preview-connection').length,
                };
                const labeledGeometryConsistent = labeledLayout.targetCount > 0 && labeledLayout.targetCount === labeledLayout.connectionCount
                    && labeledLayout.targetCount === Math.min(3, labeledLayout.capacity);
                viewMode.value = 'icons';
                viewMode.dispatchEvent(new Event('change', {bubbles: true}));
                connections.checked = true;
                connections.dispatchEvent(new Event('change', {bubbles: true}));
                const connectionsShowWorks = document.querySelectorAll('.radial-preview-connection').length > 0;
                connections.checked = false;
                connections.dispatchEvent(new Event('change', {bubbles: true}));
                const connectionsHideWorks = document.querySelectorAll('.radial-preview-connection').length === 0;
                document.querySelector('#mouse-export').click();
                const legacyConfig = JSON.parse(document.querySelector('#mouse-json').value);
                delete legacyConfig.radial.viewMode;
                legacyConfig.radial.showLabels = false;
                document.querySelector('#mouse-json').value = JSON.stringify(legacyConfig);
                document.querySelector('#mouse-import').click();
                const legacyViewModeMigrated = viewMode.value === 'icons';
                clickHome('preview-home-navigation');
                viewMode.value = 'icons';
                viewMode.dispatchEvent(new Event('change', {bubbles: true}));
                connections.checked = false;
                connections.dispatchEvent(new Event('change', {bubbles: true}));
                const commandIconUsesStableId = [...document.querySelectorAll('#mouse-radial-preview image')]
                    .some(image => image.getAttribute('href') === 'resource://ladybird/icons/commands/page-back.svg');
                const compatibilityLabelsDerived = (() => {
                    document.querySelector('#mouse-export').click();
                    const exported = JSON.parse(document.querySelector('#mouse-json').value);
                    return exported.radial.viewMode === 'icons' && exported.radial.showLabels === false && exported.radial.showConnections === false;
                })();
                const viewModeAfterCompatibility = viewMode.value;
                const showConnectionsAfterCompatibility = connections.checked;
                quickToggle.checked = true;
                quickToggle.dispatchEvent(new Event('change', {bubbles: true}));
                const toggleSyncedDropdown = document.querySelector('#mouse-field-quickClick').value === 'radial';
                const quickField = document.querySelector('#mouse-field-quickClick');
                quickField.value = 'native';
                quickField.dispatchEvent(new Event('change', {bubbles: true}));
                const dropdownSyncedToggle = !quickToggle.checked;
                quickToggle.checked = true;
                quickToggle.dispatchEvent(new Event('change', {bubbles: true}));
                const quickClickAfterToggle = quickField.value;
                const quickToggleCheckedAfterToggle = quickToggle.checked;
                const edgePolicy = document.querySelector('#mouse-field-edgePolicy');
                edgePolicy.value = 'flow';
                edgePolicy.dispatchEvent(new Event('change', {bubbles: true}));
                const rootBeforeContextSamples = returnPreviewToRoot();
                const hashBeforeSample = location.hash;
                document.querySelector('[data-mouse-sample-context="link"]').click();
                const sampleContextUpdatesMenu = previewContext.value === 'link'
                    && document.querySelector('[data-mouse-sample-context="link"]').getAttribute('aria-current') === 'true'
                    && location.hash === hashBeforeSample;
                const contextLabels = collectPreviewPages('.radial-preview-item .radial-preview-label').map(label => label.textContent);
                const contextSampleNames = collectPreviewPages('.radial-preview-item.is-native-sample').map(item => item.getAttribute('aria-label') || '');
                const contextSamplesAreReadOnly = rootBeforeContextSamples && contextSampleNames.some(label => label.includes('Open link in new tab'))
                    && contextSampleNames.some(label => label.includes('Copy link URL'))
                    && collectPreviewPages('.radial-preview-hit-target[data-entry-id]').length === 0
                    && collectPreviewPages('.radial-preview-hit-target.is-native-sample').length === 0;
                const labelsForContext = context => {
                    previewContext.value = context;
                    previewContext.dispatchEvent(new Event('change', {bubbles: true}));
                    return collectPreviewPages('.radial-preview-item.is-native-sample').map(item => item.getAttribute('aria-label') || '');
                };
                returnPreviewToRoot();
                const imageContextLabels = labelsForContext('image');
                const mediaContextLabels = labelsForContext('media');
                const siteSamplesRestrictedByContext = imageContextLabels.some(label => label.includes('Open image'))
                    && mediaContextLabels.some(label => label.includes('Play media'))
                    && !imageContextLabels.some(label => label.includes('Block element') || label.includes('Temporarily hide'))
                    && !mediaContextLabels.some(label => label.includes('Block element') || label.includes('Temporarily hide'));
                previewContext.value = 'page';
                previewContext.dispatchEvent(new Event('change', {bubbles: true}));
                returnPreviewToRoot();
                const nativePlacementControlHidden = !document.querySelector('#mouse-field-nativePlacement');
                const legacyBranchConfiguration = JSON.parse(JSON.stringify(originalConfiguration));
                legacyBranchConfiguration.radial.nativePlacement = 'branch';
                document.querySelector('#mouse-json').value = JSON.stringify(legacyBranchConfiguration);
                document.querySelector('#mouse-import').click();
                document.querySelector('#mouse-export').click();
                const legacyBranchExport = JSON.parse(document.querySelector('#mouse-json').value);
                const legacyBranchIgnoredWithoutAutosave = nativePlacementControlHidden
                    && legacyBranchExport.radial.nativePlacement === 'branch'
                    && !document.querySelector('#mouse-apply').disabled
                    && !collectPreviewPages('.radial-preview-item[data-preview-home-id="preview-context-native-menu"]').length
                    && returnPreviewToRoot()
                    && collectPreviewPages('.radial-preview-item.is-native-sample').some(item => (item.getAttribute('aria-label') || '').includes('Back'));
                const invalidLegacyPlacement = JSON.parse(JSON.stringify(originalConfiguration));
                invalidLegacyPlacement.radial.nativePlacement = 'page';
                document.querySelector('#mouse-json').value = JSON.stringify(invalidLegacyPlacement);
                document.querySelector('#mouse-import').click();
                const invalidLegacyPlacementStatus = document.querySelector('#mouse-radial-status').textContent;
                document.querySelector('#mouse-export').click();
                const afterInvalidLegacyPlacement = JSON.parse(document.querySelector('#mouse-json').value);
                const invalidLegacyPlacementRejected = invalidLegacyPlacementStatus.includes('Legacy native action placement')
                    && afterInvalidLegacyPlacement.radial.nativePlacement === 'branch';
                document.querySelector('#mouse-json').value = JSON.stringify(originalConfiguration);
                document.querySelector('#mouse-import').click();
                document.querySelector('#mouse-preview-back').click();
                document.querySelector('#mouse-add-command-select').value = 'COMMAND_PAGE_FORWARD';
                document.querySelector('#mouse-add-command').click();
                const addedNativeNeighbor = document.querySelector('#mouse-entry-tree [aria-current="true"]');
                const addedNativeNeighborId = addedNativeNeighbor?.dataset.entryId;
                document.querySelector('#mouse-export').click();
                const nativeRootAddExport = JSON.parse(document.querySelector('#mouse-json').value);
                const addedNativeNeighborEntry = nativeRootAddExport.radial.entries.find(entry => entry.id === addedNativeNeighborId);
                const nativeRootAddUsesRealRoot = !!addedNativeNeighborEntry && addedNativeNeighborEntry.command === 'COMMAND_PAGE_FORWARD';
                const nativeRootAddDoesNotSerializePreviewIds = returnPreviewToRoot() && !JSON.stringify(nativeRootAddExport).includes('preview-home')
                    && collectPreviewPages('.radial-preview-item.is-native-sample').some(item => (item.getAttribute('aria-label') || '').includes('Forward'))
                    && collectPreviewPages('.radial-preview-item[data-preview-home-id="preview-home-shortcuts"]').length > 0;
                document.querySelector('#mouse-json').value = JSON.stringify(originalConfiguration);
                document.querySelector('#mouse-import').click();
                previewContext.value = 'link';
                previewContext.dispatchEvent(new Event('change', {bubbles: true}));
                clickHome('preview-home-navigation');
                const oneSavedReloadAlias = originalReloadAliasCount;
                const reloadRowsInNavigationHome = collectPreviewPages('.radial-preview-item[data-entry-id]')
                    .filter(entry => entry.dataset.entryId === 'default-reload').length;
                const oneReloadInHome = oneSavedReloadAlias === 1 && reloadRowsInNavigationHome === 1;
                document.querySelector('#mouse-preview-back').click();
                previewContext.value = 'page';
                previewContext.dispatchEvent(new Event('change', {bubbles: true}));
                clickHome('preview-home-navigation');
                const previewAnchor = document.querySelector('#mouse-preview-anchor');
                previewAnchor.value = 'top-left';
                previewAnchor.dispatchEvent(new Event('change', {bubbles: true}));
                const flowPreview = document.querySelector('#mouse-radial-preview');
                const flowTargets = [...flowPreview.querySelectorAll('.radial-preview-item')];
                const viewBox = flowPreview.viewBox.baseVal;
                const centerX = Number(flowPreview.dataset.flowOriginX);
                const centerY = Number(flowPreview.dataset.flowOriginY);
                const centerRadius = Number(flowPreview.dataset.flowCenterRadius);
                const flowPreviewFinite = flowTargets.length > 0 && flowTargets.length === Number(flowPreview.dataset.flowCanvasEntries)
                    && flowTargets.every(item => Number.isFinite(Number(item.dataset.targetX)) && Number.isFinite(Number(item.dataset.targetY))
                        && Number.isFinite(Number(item.querySelector('.radial-preview-node')?.getAttribute('r'))));
                const flowTargetRects = flowTargets.map(item => {
                    const x = Number(item.dataset.targetX);
                    const y = Number(item.dataset.targetY);
                    const radius = Number(item.querySelector('.radial-preview-node')?.getAttribute('r'));
                    return {
                        radius,
                        node: {left:x-radius, right:x+radius, top:y-radius, bottom:y+radius},
                        caption: {left:Number(item.dataset.captionLeft), right:Number(item.dataset.captionRight), top:Number(item.dataset.captionTop), bottom:Number(item.dataset.captionBottom)},
                    };
                });
                const intersects = (a, b) => a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
                const expand = rect => ({left:rect.left-4, right:rect.right+4, top:rect.top-4, bottom:rect.bottom+4});
                const nodeSize = Math.max(24, Number(document.querySelector('#mouse-field-nodeSize').value));
                let flowTargetsNonOverlapping = true;
                for (let i = 0; i < flowTargetRects.length; ++i) {
                    const current = flowTargetRects[i];
                    for (let j = i + 1; j < flowTargetRects.length; ++j) {
                        const other = flowTargetRects[j];
                        const a = flowTargets[i];
                        const b = flowTargets[j];
                        const separated = Math.hypot(Number(a.dataset.targetX)-Number(b.dataset.targetX), Number(a.dataset.targetY)-Number(b.dataset.targetY)) + 0.01 >= current.radius + other.radius + 12;
                        const captionsClear = !intersects(expand(current.caption), expand(other.caption))
                            && !intersects(expand(current.caption), other.node)
                            && !intersects(expand(other.caption), current.node);
                        if (!separated || !captionsClear) flowTargetsNonOverlapping = false;
                    }
                    const centerRect = {left:centerX-centerRadius, right:centerX+centerRadius, top:centerY-centerRadius, bottom:centerY+centerRadius};
                    const minCenterDistance = centerRadius + current.radius + 4;
                    const centerClear = Math.hypot(Number(flowTargets[i].dataset.targetX)-centerX, Number(flowTargets[i].dataset.targetY)-centerY) >= minCenterDistance
                        && !intersects(expand(current.caption), centerRect);
                    if (!centerClear) flowTargetsNonOverlapping = false;
                }
                const captionsVisible = document.querySelector('#mouse-field-viewMode').value !== 'icons';
                const actualCenterRadius = Number(flowPreview.querySelector('.radial-preview-dead-zone')?.getAttribute('r'));
                const flowGeometryInBounds = centerX - actualCenterRadius >= 0 && centerX + actualCenterRadius <= viewBox.width
                    && centerY - actualCenterRadius >= 0 && centerY + actualCenterRadius <= viewBox.height
                    && flowTargets.length > 0 && flowTargets.length === Number(flowPreview.dataset.flowCanvasEntries) && flowTargets.every(item => {
                        const x = Number(item.dataset.targetX);
                        const y = Number(item.dataset.targetY);
                        const radius = Number(item.querySelector('.radial-preview-node')?.getAttribute('r'));
                        const nodeFits = x - radius >= 0 && x + radius <= viewBox.width && y - radius >= 0 && y + radius <= viewBox.height;
                        const captionFits = !captionsVisible || (Number(item.dataset.captionLeft) >= 0 && Number(item.dataset.captionRight) <= viewBox.width
                            && Number(item.dataset.captionTop) >= 0 && Number(item.dataset.captionBottom) <= viewBox.height);
                        return nodeFits && captionFits;
                    });
                const flowCapacity = Number(flowPreview.dataset.flowPageCapacity);
                const flowCapacityBounded = flowCapacity > 0 && flowCapacity <= Number(document.querySelector('#mouse-field-itemsPerRing').value) * 3;
                const flowAnchor = previewAnchor.value;
                const layout = document.querySelector('#mouse-field-layout');
                layout.value = 'spiral';
                layout.dispatchEvent(new Event('change', {bubbles: true}));
                const radius = document.querySelector('#mouse-field-radius');
                radius.value = '145';
                radius.dispatchEvent(new Event('change', {bubbles: true}));
                returnPreviewToRoot();
                previewContext.value = 'link';
                previewContext.dispatchEvent(new Event('change', {bubbles: true}));
                document.querySelector('#mouse-add-folder').click();
                const folderId = document.querySelector('#mouse-entry-tree [aria-current="true"]')?.dataset.entryId;
                const addCommand = commandId => {
                    const select = document.querySelector('#mouse-add-command-select');
                    select.value = commandId;
                    document.querySelector('#mouse-add-command').click();
                };
                addCommand('COMMAND_PAGE_REFRESH');
                addCommand('COMMAND_PAGE_BACK');
                document.querySelector('#mouse-entry-move-up').click();
                const folderRow = document.querySelector('#mouse-entry-tree button.mouse-entry-row[data-entry-id="' + folderId + '"]');
                folderRow.click();
                const urlLabel = document.querySelector('#mouse-new-url-label');
                const urlInput = document.querySelector('#mouse-new-url');
                urlLabel.value = 'Unsafe draft';
                urlInput.value = 'javascript:alert(1)';
                document.querySelector('#mouse-add-url').click();
                const invalidRejected = document.querySelector('#mouse-radial-status').getAttribute('role') === 'alert';
                document.querySelector('#mouse-export').click();
                const beforeSafeURL = JSON.parse(document.querySelector('#mouse-json').value);
                urlLabel.value = 'Credential URL';
                urlInput.value = 'https://user:secret@example.test/path';
                document.querySelector('#mouse-add-url').click();
                const credentialsRejected = document.querySelector('#mouse-radial-status').getAttribute('role') === 'alert';
                document.querySelector('#mouse-export').click();
                const afterCredentials = JSON.parse(document.querySelector('#mouse-json').value);
                const credentialsDidNotAdd = afterCredentials.radial.entries.find(entry => entry.id === folderId)?.children.length
                    === beforeSafeURL.radial.entries.find(entry => entry.id === folderId)?.children.length;
                urlLabel.value = 'Project site';
                urlInput.value = 'https://example.test/path';
                document.querySelector('#mouse-new-url-background').checked = true;
                document.querySelector('#mouse-add-url').click();
                document.querySelector('#mouse-export').click();
                const config = JSON.parse(document.querySelector('#mouse-json').value);
                const folder = config.radial.entries.find(entry => entry.id === folderId);
                const childOrder = folder?.children.filter(entry => entry.kind === 'command').map(entry => entry.command);
                const addedURL = folder?.children.find(entry => entry.kind === 'url');
                const folderRowForPreview = [...document.querySelectorAll('#mouse-entry-tree button.mouse-entry-row')]
                    .find(row => row.dataset.entryId === folderId);
                folderRowForPreview?.click();
                document.querySelector('#mouse-entry-open-folder').click();
                const previewSvg = document.querySelector('#mouse-radial-preview');
                previewContext.value = 'page';
                previewContext.dispatchEvent(new Event('change', {bubbles: true}));
                const urlSelector = `[data-entry-id="${addedURL?.id}"]`;
                const urlHiddenOnPage = collectPreviewPages(urlSelector).length === 0;
                previewContext.value = 'link';
                previewContext.dispatchEvent(new Event('change', {bubbles: true}));
                const urlVisibleOnLink = !!findPreviewSelector(urlSelector);
                const safeURL = folder?.children.find(entry => entry.kind === 'url');
                const urlAdded = !!safeURL && safeURL.background && safeURL.url === 'https://example.test/path';
                const createdIds = [folderId, ...(folder?.children ?? []).map(entry => entry.id)];
                const createdIdsUnique = createdIds.length === 4 && new Set(createdIds).size === createdIds.length;
                const invalidDidNotAdd = folder?.children.length === beforeSafeURL.radial.entries.find(entry => entry.id === folderId)?.children.length + 1;
                const validDraft = JSON.parse(JSON.stringify(config));
                const tryInvalidContexts = contexts => {
                    const invalid = JSON.parse(JSON.stringify(validDraft));
                    const invalidURL = invalid.radial.entries.find(entry => entry.id === folderId).children.find(entry => entry.kind === 'url');
                    invalidURL.contexts = contexts;
                    document.querySelector('#mouse-json').value = JSON.stringify(invalid);
                    document.querySelector('#mouse-import').click();
                    const rejected = document.querySelector('#mouse-radial-status').getAttribute('role') === 'alert';
                    document.querySelector('#mouse-export').click();
                    return rejected && JSON.stringify(JSON.parse(document.querySelector('#mouse-json').value)) === JSON.stringify(validDraft);
                };
                const invalidContextsRejected = tryInvalidContexts(['all', 'link']);
                const emptyContextsRejected = tryInvalidContexts([]);
                const previewEntry = findPreviewSelector('.radial-preview-hit-target[data-entry-id="' + addedURL?.id + '"]');
                if (previewEntry)
                    previewEntry.dispatchEvent(new MouseEvent('click', {bubbles: true, cancelable: true, view: window}));
                const previewSelectsTree = document.querySelector('#mouse-entry-tree button.mouse-entry-row[data-entry-id="' + addedURL?.id + '"]')?.getAttribute('aria-current') === 'true';
                config.radial.entries.push({id:'unknown-fixture-action', kind:'command', label:'Unavailable fixture command', command:'COMMAND_MOUSE_FIXTURE_UNAVAILABLE', url:'', background:false, contexts:['all'], children:[]});
                document.querySelector('#mouse-json').value = JSON.stringify(config);
                document.querySelector('#mouse-import').click();
                const unavailableRow = [...document.querySelectorAll('#mouse-entry-tree button.mouse-entry-row[data-entry-id]')].find(row => row.dataset.entryId === 'unknown-fixture-action');
                unavailableRow?.click();
                return {
                    mode: document.querySelector('input[name="mouse-mode"][value="radial"]').checked,
                    quickClick: quickClickAfterToggle,
                    quickToggleChecked: quickToggleCheckedAfterToggle,
                    toggleSyncedDropdown,
                    dropdownSyncedToggle,
                    edgePolicy: edgePolicy.value,
                    initialViewMode,
                    homeOrderIsStable,
                    homeIconsMatchNativeDescriptors,
                    allHomesReachable,
                    pagerMakesAllHomesReachable,
                    narrowCapacity,
                    narrowPageCount,
                    narrowHomeIds,
                    narrowGeometrySafe,
                    narrowPageSamplesReachable,
                    narrowPageSamplePageCount,
                    narrowPagerReachable,
                    homeDisabledById,
                    nativeSamplesAreRootReadOnly,
                    nativeAliasDeduplicatedAtRoot,
                    nativePlacementControlHidden,
                    legacyBranchIgnoredWithoutAutosave,
                    invalidLegacyPlacementRejected,
                    pageHomeIsEnabled,
                    pageContextHomeIsEmpty,
                    emptyShortcutsHomeIsDisabled,
                    pageHomeSamplesAreReadOnly,
                    noNativeSamplesWhenDisabled,
                    nativeRootAddUsesRealRoot,
                    nativeRootAddDoesNotSerializePreviewIds,
                    oneReloadInHome,
                    oneSavedReloadAlias,
                    changedAliasMovedToShortcuts,
                    changedAliasKeepsNativeReloadAtRoot,
                    changedAliasPreservedInShortcuts,
                    removedNewTabHasNoFabricatedAction,
                    siteControlsAreDistinctSamples,
                    removedSettingsHasNoFakeFallback,
                    navigationAliasHome,
                    tabAliasHome,
                    siteAliasHome,
                    toolsAliasHome,
                    contextSamplesAreReadOnly,
                    siteSamplesRestrictedByContext,
                    savedAliasesRemainWhenNativeMenuIsOff,
                    legacyViewModeMigrated,
                    labeledLayout,
                    labeledGeometryConsistent,
                    connectionsShowWorks,
                    connectionsHideWorks,
                    commandIconUsesStableId,
                    viewMode: viewModeAfterCompatibility,
                    showConnections: showConnectionsAfterCompatibility,
                    compatibilityLabelsDerived,
                    sampleContextUpdatesMenu,
                    previewContext: previewContext.value,
                    urlHiddenOnPage,
                    urlVisibleOnLink,
                    previewAnchor: flowAnchor,
                    flowCapacity,
                    flowCapacityBounded,
                    flowPreviewFinite,
                    flowGeometryInBounds,
                    flowTargetsNonOverlapping,
                    flowDebug: { viewBox:{width:viewBox.width,height:viewBox.height}, centerX, centerY, centerRadius:actualCenterRadius, nodeRadii:flowTargetRects.map(rect=>rect.radius), targetCount:flowTargets.length, canvasEntries:flowPreview.dataset.flowCanvasEntries, labeledTargetCount:labeledLayout.targetCount },
                    flowTotalEntries: Number(flowPreview.dataset.flowTotalEntries),
                    flowNote: document.querySelector('#mouse-preview-flow-note').textContent,
                    modeApplyEnabled: !modeApply.disabled,
                    mainApplyEnabled: !document.querySelector('#mouse-apply').disabled,
                    modeApplyIdCount,
                    combinedState,
                    folderId,
                    addedURLId: addedURL?.id ?? "",
                    layout: document.querySelector('#mouse-field-layout').value,
                    radius: Number(document.querySelector('#mouse-field-radius').value),
                    childOrder,
                    folderHasChildren: !!folder?.children.length,
                    unknownPreserved: !!unavailableRow && !document.querySelector('#mouse-entry-unavailable').hidden,
                    invalidRejected,
                    invalidDidNotAdd,
                    credentialsRejected,
                    credentialsDidNotAdd,
                    fieldsInitializedOnce,
                    createdIdsUnique,
                    invalidContextsRejected,
                    emptyContextsRejected,
                    fieldGroupCount: fieldGroups.length,
                    fieldIdsUnique: new Set(fieldIds).size === fieldIds.length,
                    urlAdded,
                    previewEntryFound: !!previewEntry,
                    previewSelectsTree,
                    previewLabel: document.querySelector('#mouse-radial-preview').getAttribute('aria-label'),
                    dirty: !document.querySelector('#mouse-apply').disabled,
                };
            """)
            assert mouse_setup["mode"] and mouse_setup["layout"] == "spiral" and mouse_setup["radius"] == 145, mouse_setup
            assert mouse_setup["homeOrderIsStable"] and mouse_setup["allHomesReachable"] and mouse_setup["pagerMakesAllHomesReachable"] and mouse_setup["narrowPagerReachable"] and mouse_setup["narrowCapacity"] > 0 and mouse_setup["homeIconsMatchNativeDescriptors"] and mouse_setup["pageHomeIsEnabled"] and mouse_setup["pageContextHomeIsEmpty"] and mouse_setup["emptyShortcutsHomeIsDisabled"], mouse_setup
            assert mouse_setup["nativeSamplesAreRootReadOnly"] and mouse_setup["nativeAliasDeduplicatedAtRoot"] and mouse_setup["nativePlacementControlHidden"] and mouse_setup["legacyBranchIgnoredWithoutAutosave"] and mouse_setup["invalidLegacyPlacementRejected"], mouse_setup
            assert mouse_setup["pageHomeSamplesAreReadOnly"] and mouse_setup["noNativeSamplesWhenDisabled"], mouse_setup
            assert mouse_setup["oneReloadInHome"] and mouse_setup["oneSavedReloadAlias"] == 1, mouse_setup
            assert mouse_setup["changedAliasMovedToShortcuts"] and mouse_setup["changedAliasKeepsNativeReloadAtRoot"] and mouse_setup["changedAliasPreservedInShortcuts"], mouse_setup
            assert mouse_setup["removedNewTabHasNoFabricatedAction"] and mouse_setup["siteControlsAreDistinctSamples"] and mouse_setup["removedSettingsHasNoFakeFallback"], mouse_setup
            assert mouse_setup["navigationAliasHome"] and mouse_setup["tabAliasHome"] and mouse_setup["siteAliasHome"] and mouse_setup["toolsAliasHome"], mouse_setup
            assert mouse_setup["contextSamplesAreReadOnly"] and mouse_setup["siteSamplesRestrictedByContext"] and mouse_setup["savedAliasesRemainWhenNativeMenuIsOff"], mouse_setup
            assert mouse_setup["nativeRootAddUsesRealRoot"] and mouse_setup["nativeRootAddDoesNotSerializePreviewIds"], mouse_setup
            assert mouse_setup["quickClick"] == "radial" and mouse_setup["quickToggleChecked"] and mouse_setup["toggleSyncedDropdown"] and mouse_setup["dropdownSyncedToggle"], mouse_setup
            assert mouse_setup["edgePolicy"] == "flow" and mouse_setup["previewAnchor"] == "top-left", mouse_setup
            assert mouse_setup["initialViewMode"] == "icons-labels" and mouse_setup["legacyViewModeMigrated"] and mouse_setup["viewMode"] == "icons" and not mouse_setup["showConnections"] and mouse_setup["compatibilityLabelsDerived"], mouse_setup
            assert mouse_setup["labeledLayout"]["width"] > 0 and mouse_setup["labeledLayout"]["height"] > 0 and mouse_setup["labeledGeometryConsistent"], mouse_setup
            assert mouse_setup["connectionsShowWorks"] and mouse_setup["connectionsHideWorks"] and mouse_setup["commandIconUsesStableId"], mouse_setup
            assert mouse_setup["sampleContextUpdatesMenu"] and mouse_setup["previewContext"] == "link", mouse_setup
            assert mouse_setup["urlHiddenOnPage"] and mouse_setup["urlVisibleOnLink"], mouse_setup
            assert mouse_setup["flowCapacityBounded"] and mouse_setup["flowPreviewFinite"] and mouse_setup["flowGeometryInBounds"] and mouse_setup["flowTargetsNonOverlapping"] and mouse_setup["flowTotalEntries"] >= 5 and "later pages" in mouse_setup["flowNote"], mouse_setup
            assert mouse_setup["folderHasChildren"] and mouse_setup["childOrder"] == ["COMMAND_PAGE_BACK", "COMMAND_PAGE_REFRESH"], mouse_setup
            assert mouse_setup["unknownPreserved"] and mouse_setup["dirty"], mouse_setup
            assert mouse_setup["invalidRejected"] and mouse_setup["invalidDidNotAdd"] and mouse_setup["urlAdded"], mouse_setup
            assert mouse_setup["credentialsRejected"] and mouse_setup["credentialsDidNotAdd"], mouse_setup
            assert mouse_setup["fieldsInitializedOnce"] and mouse_setup["fieldGroupCount"] == 6 and mouse_setup["fieldIdsUnique"], mouse_setup
            assert mouse_setup["modeApplyEnabled"] and mouse_setup["modeApplyEnabled"] == mouse_setup["mainApplyEnabled"] and mouse_setup["modeApplyIdCount"] == 1, mouse_setup
            assert mouse_setup["combinedState"]["quickClickDisabled"] and "quick tap for the native menu" in mouse_setup["combinedState"]["note"], mouse_setup["combinedState"]
            assert mouse_setup["createdIdsUnique"], mouse_setup
            assert mouse_setup["invalidContextsRejected"] and mouse_setup["emptyContextsRejected"], mouse_setup
            assert mouse_setup["previewEntryFound"] and mouse_setup["previewSelectsTree"], mouse_setup
            mouse_draft = script("""
                const mode = document.querySelector('input[name="mouse-mode"][value="radial"]');
                document.querySelector('#mouse-apply').focus();
                return {
                    mode: mode.checked,
                    layout: document.querySelector('#mouse-field-layout').value,
                    radius: Number(document.querySelector('#mouse-field-radius').value),
                    unavailable: document.querySelector('#mouse-entry-unavailable').hidden === false,
                    dirty: !document.querySelector('#mouse-apply').disabled,
                    preview: document.querySelector('#mouse-radial-preview').getAttribute('aria-label'),
                };
            """)
            assert mouse_draft == {"mode": True, "layout": "spiral", "radius": 145, "unavailable": True, "dirty": True, "preview": "Non-executing radial menu preview"}, mouse_draft
            folder_preview = script("""const folder = [...document.querySelectorAll('#mouse-entry-tree button.mouse-entry-row[data-entry-id]')].find(row => row.dataset.entryId === arguments[0]); if (!folder) return { opened: false }; folder.click(); document.querySelector('#mouse-entry-open-folder').click(); return { opened: true };""", mouse_setup["folderId"])
            assert folder_preview["opened"], folder_preview
            folder_preview_positioned = wait_for("""(() => {
                const scene = document.querySelector('#mouse-playground')?.getBoundingClientRect();
                const menu = document.querySelector('#mouse-floating-menu')?.getBoundingClientRect();
                const svg = document.querySelector('#mouse-radial-preview')?.getBoundingClientRect();
                return !!scene && !!menu && !!svg && svg.width > 0
                    && menu.left >= scene.left && menu.top >= scene.top
                    && menu.right <= scene.right && menu.bottom <= scene.bottom;
            })()""")
            assert folder_preview_positioned.get("result"), folder_preview_positioned

            script("document.querySelector('#mouse-playground').scrollIntoView({block: 'center', inline: 'nearest'});")
            playground_visible = wait_for("(() => { const scene = document.querySelector('#mouse-playground')?.getBoundingClientRect(); const handle = document.querySelector('#mouse-preview-drag-handle')?.getBoundingClientRect(); return !!scene && !!handle && scene.top >= 0 && scene.bottom <= innerHeight && handle.top >= 0 && handle.bottom <= innerHeight; })()")
            assert playground_visible.get("result"), playground_visible
            drag_points = script("""
                const handle = document.querySelector('#mouse-preview-drag-handle').getBoundingClientRect();
                const hub = document.querySelector('#mouse-radial-preview').getBoundingClientRect();
                const photo = document.querySelector('[data-mouse-sample-context="image"]').getBoundingClientRect();
                return {
                    start: [Math.round(handle.left + handle.width / 2), Math.round(handle.top + handle.height / 2)],
                    delta: [Math.round(photo.left + photo.width / 2 - hub.left - hub.width / 2), Math.round(photo.top + photo.height / 2 - hub.top - hub.height / 2)],
                    urlVisibleBefore: !!document.querySelector('#mouse-radial-preview [data-entry-id="' + arguments[0] + '"]'),
                    hrefBefore: location.href,
                };
            """, mouse_setup["addedURLId"])
            command("actions", {"actions": [{
                "type": "pointer", "id": "mouse-preview-drag", "parameters": {"pointerType": "mouse"},
                "actions": [
                    {"type": "pointerMove", "origin": "viewport", "x": drag_points["start"][0], "y": drag_points["start"][1]},
                    {"type": "pointerDown", "button": 0},
                    {"type": "pointerMove", "origin": "pointer", "x": drag_points["delta"][0], "y": drag_points["delta"][1], "duration": 250},
                    {"type": "pointerUp", "button": 0},
                ],
            }]})
            parked_context = wait_for("""(() => {
                const svg = document.querySelector('#mouse-radial-preview').getBoundingClientRect();
                const photo = document.querySelector('[data-mouse-sample-context="image"]').getBoundingClientRect();
                const x = svg.left + svg.width / 2;
                const y = svg.top + svg.height / 2;
                return document.querySelector('#mouse-preview-context').value === 'image'
                    && x >= photo.left && x <= photo.right && y >= photo.top && y <= photo.bottom;
            })()""")
            assert parked_context.get("result"), parked_context
            assert drag_points["urlVisibleBefore"], drag_points
            parked_position_after_edit = script("""
                const menu = document.querySelector('#mouse-floating-menu').getBoundingClientRect();
                const row = [...document.querySelectorAll('#mouse-entry-tree button.mouse-entry-row')]
                    .find(candidate => candidate.dataset.entryId === arguments[0]);
                row?.click();
                const after = document.querySelector('#mouse-floating-menu').getBoundingClientRect();
                return {
                    context: document.querySelector('#mouse-preview-context').value,
                    leftDelta: Math.abs(menu.left - after.left),
                    topDelta: Math.abs(menu.top - after.top),
                    photoContext: document.querySelector('[data-mouse-sample-context="image"]').getAttribute('aria-current'),
                    urlHiddenOnPhoto: !document.querySelector('#mouse-radial-preview [data-entry-id="' + arguments[0] + '"]'),
                    hrefUnchanged: location.href === arguments[1],
                };
            """, mouse_setup["addedURLId"], drag_points["hrefBefore"])
            assert parked_position_after_edit["context"] == "image" and parked_position_after_edit["leftDelta"] < 1 and parked_position_after_edit["topDelta"] < 1 and parked_position_after_edit["photoContext"] == "true" and parked_position_after_edit["urlHiddenOnPhoto"] and parked_position_after_edit["hrefUnchanged"], parked_position_after_edit
            # Restore the intended final persisted settings after the earlier import/round-trip cases.
            final_quick = script("const field = document.querySelector('#mouse-field-quickClick'); field.value = 'radial'; field.dispatchEvent(new Event('change', {bubbles:true})); const view = document.querySelector('#mouse-field-viewMode'); view.value = 'icons'; view.dispatchEvent(new Event('change', {bubbles:true})); const connections = document.querySelector('#mouse-field-showConnections'); connections.checked = false; connections.dispatchEvent(new Event('change', {bubbles:true})); return {quickClick:field.value, viewMode:view.value, showConnections:connections.checked};")
            assert final_quick == {"quickClick":"radial", "viewMode":"icons", "showConnections":False}, final_quick
            mouse_applied = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'mouseSettingsResult') return;
                        document.removeEventListener('WebUIMessage', listener);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    document.querySelector('#mouse-mode-apply').click();
                    """,
                    "args": [],
                },
            )
            assert mouse_applied["success"] is True and mouse_applied["revision"] == 1, mouse_applied
            apply_controls = script("""return { top: document.querySelector('#mouse-mode-apply').disabled, bottom: document.querySelector('#mouse-apply').disabled };""")
            assert apply_controls == {"top": True, "bottom": True}, apply_controls
            mouse_reload = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'loadSettings' || !Object.hasOwn(event.detail.data, 'mouse')) return;
                        document.removeEventListener('WebUIMessage', listener);
                        done(event.detail.data.mouse);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [],
                },
            )
            assert mouse_reload["mode"] == "radial" and mouse_reload["radial"]["layout"] == "spiral", mouse_reload
            assert mouse_reload["radial"]["quickClick"] == "radial" and mouse_reload["radial"]["edgePolicy"] == "flow", mouse_reload
            assert mouse_reload["radial"]["viewMode"] == "icons" and mouse_reload["radial"]["showLabels"] is False and mouse_reload["radial"]["showConnections"] is False, mouse_reload
            mouse_reload_controls = script("""return { quickRightClick: document.querySelector('#mouse-quick-radial').checked, edgePolicy: document.querySelector('#mouse-field-edgePolicy').value, previewAnchor: document.querySelector('#mouse-preview-anchor').value };""")
            assert mouse_reload_controls == {"quickRightClick": True, "edgePolicy": "flow", "previewAnchor": "top-left"}, mouse_reload_controls
            assert any(entry.get("command") == "COMMAND_MOUSE_FIXTURE_UNAVAILABLE" for entry in mouse_reload["radial"]["entries"]), mouse_reload
            saved_folder = next((entry for entry in mouse_reload["radial"]["entries"] if entry.get("kind") == "submenu"), None)
            assert saved_folder is not None and [child.get("command") for child in saved_folder["children"] if child.get("kind") == "command"] == ["COMMAND_PAGE_BACK", "COMMAND_PAGE_REFRESH"], mouse_reload
            saved_url = next((child for child in saved_folder["children"] if child.get("kind") == "url"), None) if saved_folder else None
            assert saved_url and saved_url.get("label") == "Project site" and saved_url.get("url") == "https://example.test/path" and saved_url.get("background") is True and saved_url.get("contexts") == ["link"] and saved_url.get("command") == "" and saved_url.get("children") == [], mouse_reload
            reset_draft = script("""
                const exportConfig = () => { document.querySelector('#mouse-export').click(); return JSON.parse(document.querySelector('#mouse-json').value); };
                const before = exportConfig();
                document.querySelector('#mouse-reset-defaults').click();
                document.querySelector('#mouse-reset-cancel').click();
                const afterCancel = exportConfig();
                document.querySelector('#mouse-reset-defaults').click();
                document.querySelector('#mouse-reset-confirm').click();
                const defaults = exportConfig();
                return {
                    cancelPreservedDraft: JSON.stringify(before) === JSON.stringify(afterCancel),
                    confirmedDraftOnly: defaults.mode === 'gestures' && defaults.radial.entries.length === 5
                        && defaults.radial.edgePolicy === 'flow' && defaults.radial.quickClick === 'native'
                        && !document.querySelector('#mouse-quick-radial').checked
                        && !document.querySelector('#mouse-apply').disabled,
                    modeResetToGestures: document.querySelector('input[name="mouse-mode"][value="gestures"]').checked,
                };
            """)
            assert reset_draft == {"cancelPreservedDraft": True, "confirmedDraftOnly": True, "modeResetToGestures": True}, reset_draft

            initial = script("""
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
                    applyDisabled: document.querySelector('#gesture-apply').disabled,
                };
            """)
            assert initial == {"enabled": True, "threshold": 20, "sequence": "L", "applyDisabled": True}, initial

            recorder_guards = script("""
                const exportConfig = () => {
                    document.querySelector('#gesture-export').click();
                    return JSON.parse(document.querySelector('#gesture-json').value);
                };
                const before = exportConfig();
                document.querySelector('#gesture-record-open').click();
                document.querySelector('#gesture-mapping-remove').click();
                const afterRemove = exportConfig();
                const removeWasRolledBack = JSON.stringify(before) === JSON.stringify(afterRemove)
                    && document.querySelector('#gesture-record-pad').dataset.armed === 'false';
                document.querySelector('#gesture-record-open').click();
                const imported = {...before, enabled: false};
                document.querySelector('#gesture-json').value = JSON.stringify(imported);
                document.querySelector('#gesture-import').click();
                const afterImportAttempt = exportConfig();
                const importWasCancelled = JSON.stringify(before) === JSON.stringify(afterImportAttempt)
                    && document.querySelector('#gesture-record-pad').dataset.armed === 'false';
                document.querySelector('#gesture-record-open').click();
                document.querySelector('#gesture-reset-all').click();
                const afterResetAttempt = exportConfig();
                const resetWasCancelled = JSON.stringify(before) === JSON.stringify(afterResetAttempt)
                    && document.querySelector('#gesture-record-pad').dataset.armed === 'false'
                    && !document.querySelector('#gesture-reset-dialog').open;
                document.querySelector('#gesture-add-binding').click();
                document.querySelector('#gesture-command-list [data-command-id=\"COMMAND_PAGE_BACK\"]').click();
                const enabled = document.querySelector('#gesture-enabled');
                enabled.checked = false;
                enabled.dispatchEvent(new Event('change', {bubbles: true}));
                const afterBasicEdit = exportConfig();
                return {
                    removeWasRolledBack,
                    importWasCancelled,
                    resetWasCancelled,
                    basicEditWasCancelled: JSON.stringify(before) === JSON.stringify(afterBasicEdit)
                        && enabled.checked === true
                        && document.querySelector('#gesture-apply').disabled
                        && document.querySelector('#gesture-record-pad').dataset.armed === 'false',
                };
            """)
            assert recorder_guards == {"removeWasRolledBack": True, "importWasCancelled": True, "resetWasCancelled": True, "basicEditWasCancelled": True}, recorder_guards

            script("""
                const enabled = document.querySelector('#gesture-enabled');
                enabled.checked = false;
                enabled.dispatchEvent(new Event('change', {bubbles: true}));
                const threshold = document.querySelector('#gesture-threshold');
                threshold.value = '37';
                threshold.dispatchEvent(new Event('change', {bubbles: true}));
                document.querySelector('#gesture-export').click();
                const json = document.querySelector('#gesture-json');
                const config = JSON.parse(json.value);
                config.bindings[0].sequence = 'LU';
                config.bindings.push({trigger: 'stroke', sequence: 'UU', overLink: false, command: 'COMMAND_REMOVED_FIXTURE'});
                json.value = JSON.stringify(config);
                document.querySelector('#gesture-import').click();
            """)
            applied = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'gestureSettingsResult') return;
                        document.removeEventListener('WebUIMessage', listener);
                        setTimeout(() => done(event.detail.data), 0);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    document.querySelector('#gesture-apply').click();
                    """,
                    "args": [],
                },
            )
            assert applied["success"] is True, f"Edited gesture settings were rejected: {applied}"
            assert applied["revision"] == 1, f"Apply acknowledgement did not match this page's revision: {applied}"
            applied_status = script("return document.querySelector('#gesture-status').textContent")
            assert applied_status == "Gesture settings applied.", applied_status
            apply_during_recording = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'gestureSettingsResult') return;
                        document.removeEventListener('WebUIMessage', listener);
                        setTimeout(() => done({
                            result: event.detail.data,
                            threshold: Number(document.querySelector('#gesture-threshold').value),
                            recordingClosed: document.querySelector('#gesture-record-pad').dataset.armed === 'false'
                                && document.querySelector('#gesture-record-cancel').disabled,
                            status: document.querySelector('#gesture-status').textContent,
                        }), 0);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    const threshold = document.querySelector('#gesture-threshold');
                    threshold.value = '38';
                    threshold.dispatchEvent(new Event('change', {bubbles: true}));
                    document.querySelector('#gesture-apply').click();
                    document.querySelector('#gesture-record-open').click();
                    """,
                    "args": [],
                },
            )
            assert apply_during_recording["result"]["success"] is True and apply_during_recording["result"]["revision"] == 2, apply_during_recording
            assert apply_during_recording["threshold"] == 38 and apply_during_recording["recordingClosed"], apply_during_recording
            assert "recording was cancelled" in apply_during_recording["status"], apply_during_recording
            refresh_result = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const firstBindingSequence = document.querySelector('#gesture-binding-command');
                    const statusBeforeRefresh = document.querySelector('#gesture-status').textContent;
                    const listener = event => {
                        if (event.detail.name !== 'loadSettings' || !Object.hasOwn(event.detail.data, 'gestures')) return;
                        document.removeEventListener('WebUIMessage', listener);
                        setTimeout(() => done({
                            hasGestures: Object.hasOwn(event.detail.data, 'gestures'),
                            status: document.querySelector('#gesture-status').textContent,
                            statusBeforeRefresh,
                            sameControl: firstBindingSequence === document.querySelector('#gesture-binding-command'),
                        }), 0);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [],
                },
            )
            assert refresh_result["hasGestures"], refresh_result
            expected_status = "Settings response received; the active recording was cancelled. Start it again if needed."
            assert refresh_result["statusBeforeRefresh"] == expected_status, refresh_result
            assert refresh_result["status"] == expected_status, refresh_result
            assert refresh_result["sameControl"], "An identical settings broadcast rerendered the binding control"
            edited = script("""
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
                };
            """)
            assert edited == {"enabled": False, "threshold": 38, "sequence": "LU"}, edited

            export_result = script("""
                document.querySelector('#gesture-export').click();
                return {
                    status: document.querySelector('#gesture-status').textContent,
                    config: JSON.parse(document.querySelector('#gesture-json').value),
                };
            """)
            assert export_result["status"] == "JSON copied into the Advanced field. Copy it to save a file.", export_result
            assert export_result["config"]["enabled"] is False, export_result
            assert export_result["config"]["threshold"] == 38, export_result
            assert export_result["config"]["bindings"][0]["sequence"] == "LU", export_result

            imported_config = {**export_result["config"], "enabled": True, "threshold": 43}
            imported_draft = script("""
                const config = arguments[0];
                const input = document.querySelector('#gesture-json');
                input.value = JSON.stringify(config);
                document.querySelector('#gesture-import').click();
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
                    status: document.querySelector('#gesture-status').textContent,
                    applyDisabled: document.querySelector('#gesture-apply').disabled,
                };
            """, imported_config)
            assert imported_draft == {
                "enabled": True,
                "threshold": 43,
                "sequence": "LU",
                "status": "Imported to the draft. Select Apply to save.",
                "applyDisabled": False,
            }, imported_draft
            unavailable_command = script("""
                const row = [...document.querySelectorAll('#gesture-binding-list [role=option]')]
                    .find(option => option.textContent.includes('COMMAND_REMOVED_FIXTURE'));
                row?.click();
                const unavailable = [...document.querySelector('#gesture-binding-command').options]
                    .find(option => option.value === 'COMMAND_REMOVED_FIXTURE');
                const result = {visible: !!row, label: row?.textContent, retainedDisabled: !!unavailable && unavailable.disabled};
                document.querySelector('#gesture-binding-list [role=option]')?.click();
                return result;
            """)
            assert unavailable_command["visible"] and "Unavailable command" in unavailable_command["label"] and unavailable_command["retainedDisabled"], unavailable_command

            saved_before_import_apply = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'loadSettings' || !Object.hasOwn(event.detail.data, 'gestures')) return;
                        document.removeEventListener('WebUIMessage', listener);
                        done(event.detail.data.gestures);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [],
                },
            )
            assert saved_before_import_apply["enabled"] is False, saved_before_import_apply
            assert saved_before_import_apply["threshold"] == 38, saved_before_import_apply
            assert saved_before_import_apply["bindings"][0]["sequence"] == "LU", saved_before_import_apply

            malformed_import = script("""
                const input = document.querySelector('#gesture-json');
                input.value = '{ malformed';
                document.querySelector('#gesture-import').click();
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
                    status: document.querySelector('#gesture-status').textContent,
                    applyDisabled: document.querySelector('#gesture-apply').disabled,
                };
            """)
            assert malformed_import == {
                "enabled": True,
                "threshold": 43,
                "sequence": "LU",
                "status": "Could not parse gesture settings JSON.",
                "applyDisabled": False,
            }, malformed_import

            imported_apply = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'gestureSettingsResult') return;
                        document.removeEventListener('WebUIMessage', listener);
                        setTimeout(() => done(event.detail.data), 0);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    document.querySelector('#gesture-apply').click();
                    """,
                    "args": [],
                },
            )
            assert imported_apply["success"] is True, imported_apply
            assert imported_apply["revision"] == 3, imported_apply

            invalid_result = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'gestureSettingsResult') return;
                        document.removeEventListener('WebUIMessage', listener);
                        setTimeout(() => done(event.detail.data), 0);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    ladybird.sendMessage('setGestureSettings', {
                        revision: 90001,
                        settings: {
                            version: 1, enabled: true, rightButtonEnabled: true,
                            altLeftEnabled: false, rockerEnabled: true, threshold: 0,
                            timeoutMs: 10000, bindings: [],
                        },
                    });
                    """,
                    "args": [],
                },
            )
            assert invalid_result["success"] is False, invalid_result
            assert "invalid" in invalid_result["message"].lower(), invalid_result

            command("url", {"url": "about:blank"})
            command("url", {"url": "about:settings#gestures"})
            restored = wait_for("document.querySelector('#gesture-status').textContent === 'Gesture settings loaded.'")
            assert restored.get("result"), f"Gesture settings did not reload: {restored}"
            persisted = script("""
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
                };
            """)
            imported_expected = {"enabled": True, "threshold": 43, "sequence": "LU"}
            assert persisted == imported_expected, f"Invalid config changed saved gesture settings: {persisted}"

            reset = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'gestureSettingsResult') return;
                        document.removeEventListener('WebUIMessage', listener);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    document.querySelector('#gesture-reset-all').click();
                    document.querySelector('#gesture-reset-confirm').click();
                    document.querySelector('#gesture-apply').click();
                    """,
                    "args": [],
                },
            )
            assert reset["success"] is True, f"Default gesture settings were rejected: {reset}"
            assert reset["revision"] == 1, f"Reset acknowledgement did not match the page revision: {reset}"
            default_state = script("""
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
                };
            """)
            assert default_state == {"enabled": True, "threshold": 20, "sequence": "L"}, default_state

            command("url", {"url": "about:blank"})
            command("url", {"url": "about:settings#gestures"})
            reloaded_defaults = wait_for("document.querySelector('#gesture-status').textContent === 'Gesture settings loaded.'")
            assert reloaded_defaults.get("result"), f"Reset gesture settings did not reload: {reloaded_defaults}"
            assert script("return document.querySelector('#gesture-enabled').checked && Number(document.querySelector('#gesture-threshold').value) === 20"), "Reset defaults were not persisted"

            status, payload, raw = helpers["request"](port, "DELETE", f"/session/{session}")
            assert status == 200 and payload == {"value": None}, f"Delete Session failed: {raw}"
            session = None
        finally:
            if session is not None:
                helpers["request"](port, "DELETE", f"/session/{session}")
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
        if process.returncode not in (0, -15):
            raise RuntimeError(f"WebDriver exited with status {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description="Exercise gesture settings persistence in a fresh headless Ladybird profile")
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
