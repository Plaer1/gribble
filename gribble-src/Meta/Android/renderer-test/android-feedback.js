
// Keep Gribble's config and crash mode controls. Android owns the exit history.
{
    const hide = node => node.style.setProperty("display", "none", "important");
    hide(crashReportsWaitingGroup);
    const group = document.querySelector("#open-crash-reports").closest(".card-group");
    const modes = document.querySelectorAll("#tab-feedback .crash-mode-text");
    modes[0].firstChild.textContent = uiText("Review crashes on this device");
    modes[0].querySelector(".description").textContent = uiText("Show recent crashes and freezes since enabling review. Nothing is uploaded.");
    modes[1].firstChild.textContent = uiText("Turn off review");
    modes[1].querySelector(".description").textContent = uiText("Forget the start time. Android manages its own records.");
    const note = document.createElement("p");
    note.className = "description";
    note.textContent = uiText("View local summaries, copy diagnostics or open Gribble issues in the Android browser.");
    const button = document.createElement("button");
    button.className = "secondary-button";
    button.textContent = uiText("Review after Apply");
    button.id = "android-feedback";
    group.replaceChildren(note,button);
}
