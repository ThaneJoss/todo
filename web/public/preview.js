const video = document.getElementById("demo");
const toggle = document.getElementById("demo-toggle");
const fileLink = document.getElementById("demo-file");
const label = document.getElementById("demo-label");

// Keep the poster unobstructed until the visitor starts the recording.
video.controls = false;
toggle.hidden = false;

toggle.addEventListener("click", async () => {
  if (!video.paused) {
    video.pause();
    return;
  }

  video.controls = true;
  try {
    await video.play();
  } catch (error) {
    if (error.name !== "AbortError") {
      fileLink.hidden = false;
      if (document.activeElement === toggle) fileLink.focus();
      toggle.hidden = true;
    }
  }
});

function updatePlayback() {
  toggle.classList.toggle("playing", !video.paused);
  label.textContent = video.ended ? "重播演示" : video.paused ? "播放演示" : "暂停演示";
}

video.addEventListener("play", updatePlayback);
video.addEventListener("pause", updatePlayback);
video.addEventListener("ended", updatePlayback);
