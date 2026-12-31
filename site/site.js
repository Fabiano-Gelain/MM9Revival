// Picture viewer: one pair at a time, click or arrow keys switch between the original and the mod.
const viewer = document.getElementById("viewer");
const big = viewer.querySelector("img");
let pair = null;

function show(side) {
  const img = pair.querySelector("." + side + " img");
  big.src = img.dataset.full || img.src;
  big.alt = img.alt;
  viewer.dataset.side = side;
  viewer.querySelectorAll("[data-side]").forEach(b => b.setAttribute("aria-pressed", b.dataset.side === side));
}

const other = () => show(viewer.dataset.side === "a" ? "b" : "a");

document.querySelectorAll(".pair button").forEach(b => b.addEventListener("click", () => {
  pair = b.closest(".pair");
  show(b.className);
  viewer.showModal();
}));
big.addEventListener("click", other);
viewer.addEventListener("click", e => {
  if (e.target === viewer) viewer.close();
  const side = e.target.dataset.side;
  if (e.target.tagName === "BUTTON") side ? show(side) : viewer.close();
});
viewer.addEventListener("keydown", e => {
  if (e.key === "ArrowLeft" || e.key === "ArrowRight") { e.preventDefault(); other(); }
});

document.querySelectorAll(".slide input").forEach(r => r.addEventListener("input", () =>
  r.closest(".slide").style.setProperty("--x", r.value + "%")));

const tabs = [...document.querySelectorAll(".tabs button")];
const pages = [...document.querySelectorAll(".launcher img")];
tabs.forEach((t, i) => t.addEventListener("click", () => {
  tabs.forEach((o, k) => o.setAttribute("aria-selected", k === i));
  pages.forEach((p, k) => { p.hidden = k !== i; });
}));
