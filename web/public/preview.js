const video = document.getElementById("demo");
const toggle = document.getElementById("demo-toggle");
const fileLink = document.getElementById("demo-file");

// The poster gets a single play button. Native controls take over during playback.
video.controls = false;
toggle.hidden = false;

toggle.addEventListener("click", async () => {
  try {
    await video.play();
    video.controls = true;
    if (document.activeElement === toggle) video.focus({ preventScroll: true });
  } catch (error) {
    if (error.name === "AbortError") return;
    fileLink.hidden = false;
    if (document.activeElement === toggle) fileLink.focus();
  }
  toggle.hidden = true;
});
