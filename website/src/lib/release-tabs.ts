/** Enhance ordinary channel anchors; without JavaScript every section remains readable. */
export function installReleaseTabs(root: HTMLElement) {
  const list = root.querySelector<HTMLElement>('[data-release-tablist]');
  const tabs = [...root.querySelectorAll<HTMLAnchorElement>('[data-release-tab]')];
  const panels = [...root.querySelectorAll<HTMLElement>('[data-release-panel]')];
  if (!list || tabs.length !== 3 || panels.length !== tabs.length || root.classList.contains('is-enhanced')) return;
  list.setAttribute('role', 'tablist');
  tabs.forEach((tab, index) => {
    tab.setAttribute('role', 'tab');
    tab.setAttribute('aria-controls', panels[index].id);
    panels[index].setAttribute('role', 'tabpanel');
    panels[index].setAttribute('aria-labelledby', tab.id);
    panels[index].tabIndex = 0;
  });
  function activate(index: number, focus = false, share = false) {
    tabs.forEach((tab, i) => {
      tab.setAttribute('aria-selected', String(i === index));
      tab.tabIndex = i === index ? 0 : -1;
      panels[i].hidden = i !== index;
    });
    if (focus) tabs[index].focus();
    if (share) window.history.replaceState(null, '', `#${panels[index].id}`);
  }
  tabs.forEach((tab, index) => {
    tab.addEventListener('click', event => {
      // Preserve ordinary modified-click navigation to a channel's anchor.
      if (event.ctrlKey || event.metaKey || event.shiftKey || event.altKey) return;
      event.preventDefault();
      activate(index, false, true);
    });
    tab.addEventListener('keydown', event => {
      let next = index;
      if (event.key === 'ArrowRight') next = (index + 1) % tabs.length;
      else if (event.key === 'ArrowLeft') next = (index + tabs.length - 1) % tabs.length;
      else if (event.key === 'Home') next = 0;
      else if (event.key === 'End') next = tabs.length - 1;
      else if (event.key !== ' ') return;
      event.preventDefault();
      activate(next, true, true);
    });
  });
  const linked = panels.findIndex(panel => `#${panel.id}` === window.location.hash);
  const preferred = tabs.findIndex(tab => tab.dataset.releaseTab === root.dataset.defaultChannel);
  activate(linked >= 0 ? linked : Math.max(0, preferred));
  root.classList.add('is-enhanced');
  window.addEventListener('hashchange', () => {
    const index = panels.findIndex(panel => `#${panel.id}` === window.location.hash);
    if (index >= 0) activate(index);
  });
}
