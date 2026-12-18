export function mountEnvironmentControls(gui) {
  const folder = gui.addFolder("环境");
  const state = {
    skyAtmosphere: true,
    groundAtmosphere: true,
    clouds: true,
    lighting: true,
    shadows: false,
  };
  let viewer = null;

  function apply() {
    if (!viewer) return;
    const scene = viewer.scene;
    if (scene.skyAtmosphere) scene.skyAtmosphere.show = state.skyAtmosphere;
    scene.globe.showGroundAtmosphere = state.groundAtmosphere;
    scene.clouds.show = state.clouds;
    scene.globe.enableLighting = state.lighting;
    viewer.shadows = state.shadows;
  }

  const controllers = [
    folder.add(state, "skyAtmosphere").name("天空大气"),
    folder.add(state, "groundAtmosphere").name("地表大气"),
    folder.add(state, "clouds").name("体积云"),
    folder.add(state, "lighting").name("光照"),
    folder.add(state, "shadows").name("太阳阴影"),
  ];
  for (const control of controllers) {
    control.onChange(apply);
    control.disable();
  }

  return {
    attach(next) {
      viewer = next;
      for (const control of controllers) control.enable();
      apply();
    },
    detach() {
      viewer = null;
      for (const control of controllers) control.disable();
    },
  };
}
