function creditUrl(value, image = false) {
  if (image && /^data:image\/(?:png|jpeg|gif|webp);base64,[a-z\d+/=]+$/i.test(value)) return value;
  try {
    const url = new URL(value);
    if (url.protocol === "https:" || (!image && url.protocol === "http:")) return url.href;
  } catch {
    // Some providers send text with no URL.
  }
  return null;
}

function appendCredit(parent, node, showIonBadge) {
  if (node.nodeType === Node.TEXT_NODE) {
    parent.append(node.textContent);
    return;
  }
  if (node.nodeType !== Node.ELEMENT_NODE) return;

  if (node.localName === "img") {
    const src = creditUrl(node.getAttribute("src"), true);
    if (src && (!showIonBadge || src !== "https://assets.ion.cesium.com/ion-credit.png")) {
      const image = document.createElement("img");
      image.src = src;
      image.alt = node.getAttribute("alt") || node.getAttribute("title") || "";
      image.referrerPolicy = "no-referrer";
      parent.append(image);
    }
    return;
  }

  let container = parent;
  if (node.localName === "a") {
    const href = creditUrl(node.getAttribute("href"));
    if (href) {
      container = document.createElement("a");
      container.href = href;
      container.target = "_blank";
      container.rel = "noopener noreferrer";
    }
  } else if (node.localName === "br") {
    parent.append(" ");
    return;
  } else if (!["span", "div", "p", "strong", "b", "em", "i", "small"].includes(node.localName)) {
    return;
  }

  for (const child of node.childNodes) appendCredit(container, child, showIonBadge);
  if (container !== parent && container.hasChildNodes()) parent.append(container);
}

function fillCredits(list, credits, showIonBadge) {
  list.replaceChildren();
  for (const html of credits) {
    if (typeof html !== "string") continue;
    // Template input is inert. Only the allowed credit text, links and images are copied out.
    const template = document.createElement("template");
    template.innerHTML = html;
    const line = document.createElement("li");
    for (const node of template.content.childNodes) appendCredit(line, node, showIonBadge);
    if (line.textContent.trim() || line.querySelector("img")) list.append(line);
  }
}

export function mountCredits(container) {
  const logo = container.querySelector(".ion-logo");
  const mandatory = container.querySelector(".credit-inline");
  const popover = container.querySelector("details");
  const all = popover.querySelector("ul");

  popover.addEventListener("keydown", (event) => {
    if (event.key === "Escape" && popover.open) {
      event.stopPropagation();
      popover.open = false;
      popover.querySelector("summary").focus();
    }
  });

  return function updateCredits(message = {}) {
    const onScreen = Array.isArray(message.onScreen) ? message.onScreen : [];
    const details = Array.isArray(message.details) ? message.details : [];
    const showIonBadge = message.cesiumIon === true;
    fillCredits(mandatory, onScreen, showIonBadge);
    fillCredits(all, details, showIonBadge);
    if (typeof message.text === "string" && message.text && !onScreen.length && !details.length) {
      const legacy = document.createElement("li");
      legacy.textContent = message.text;
      mandatory.append(legacy);
    }
    logo.hidden = !showIonBadge;
    mandatory.hidden = !mandatory.childElementCount;
    popover.hidden = !all.childElementCount;
    if (popover.hidden) popover.open = false;
    container.hidden = logo.hidden && mandatory.hidden && popover.hidden;
  };
}
