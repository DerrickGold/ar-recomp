"""The action editor remains a single, offline artifact with lossless input data."""
from html.parser import HTMLParser
import base64
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from action_editor.build import SOURCES, SCRIPT_SOURCE, build_document, preview_settings


class Scripts(HTMLParser):
    def __init__(self, html):
        super().__init__()
        self.sources = []
        self.bodies = []
        self.active = False
        self.feed(html)

    def handle_starttag(self, tag, attrs):
        if tag == "script":
            self.sources.append(dict(attrs).get("src"))
            self.bodies.append("")
            self.active = True

    def handle_endtag(self, tag):
        if tag == "script":
            self.active = False

    def handle_data(self, data):
        if self.active:
            self.bodies[-1] += data


class ActionEditorBuildTest(unittest.TestCase):
    def test_voxel_face_art_workflow(self):
        subprocess.run(['node', str(ROOT / 'tests/action_editor_face_art.test.mjs')], check=True)

    def test_settings_modal_control_lifecycle(self):
        subprocess.run(['node', str(ROOT / 'tests/action_editor_layout.test.mjs')], check=True)

    def test_project_archive_interoperability_and_rejection(self):
        subprocess.run(['node', str(ROOT / 'tests/action_editor_project_archive.test.mjs')], check=True)

    def test_bundled_effects_match_canonical_data(self):
        subprocess.run([sys.executable, str(ROOT / 'tools/generate_effect_defaults.py'),
                        '--check'], check=True)

    def test_regional_terrain_switching_and_scoped_ini(self):
        # Compare the editor against matrices emitted by the game's actual
        # camera math, including tilt/depth/aspect combinations.
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, executable, golden = root / 'camera.c', root / 'camera', root / 'camera.json'
            source.write_text(r'''
#include <stdio.h>
#include "render/scene3d_math.h"
int main(void) {
  const float tilts[][2]={{0,0},{.15f,-.2f},{-.2f,.3f}};
  const float distances[]={3.25f,5};
  const float depths[]={-.45f,0,.15f};
  int first=1;
  printf("[");
  for(int a=0;a<2;a++)for(int t=0;t<3;t++)for(int d=0;d<2;d++)for(int z=0;z<3;z++) {
    int w=a?1920:1600,h=a?1080:1000;
    Scene3DCamera camera={tilts[t][0],tilts[t][1],distances[d],.4f};
    float matrix[16];Scene3D_BuildViewProjection(&camera,w,h,matrix);
    printf("%s{\"tiltX\":%.9g,\"tiltY\":%.9g,\"distance\":%.9g,\"width\":%d,\"height\":%d,\"depth\":%.9g,\"matrix\":[",
      first?"":",",camera.tilt_x,camera.tilt_y,camera.distance,w,h,depths[z]);
    first=0;
    for(int i=0;i<16;i++)printf("%s%.9g",i?",":"",matrix[i]);
    printf("]}");
  }
  printf("]");return 0;
}
''')
            subprocess.run(['cc', '-std=c11', '-I', str(ROOT / 'src'), str(source),
                            str(ROOT / 'src/render/scene3d_math.c'), '-lm', '-o', str(executable)], check=True)
            golden.write_bytes(subprocess.check_output([str(executable)]))
            subprocess.run(["node", str(ROOT / "tests/action_editor_terrain.test.mjs"),
                            "", str(golden)], check=True)

    def test_bundle_has_no_external_scripts_and_preserves_source_order(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rooms = root / "rooms.json"
            rooms.write_text('{"rooms":[],"blobs":[]}')
            scripts = Scripts(build_document(rooms, root / "absent.ini"))
            names = SCRIPT_SOURCE.findall((SOURCES / "editor.body.html").read_text())
            self.assertEqual(len(scripts.bodies), len(names) + 2)
            self.assertTrue(all(source is None for source in scripts.sources))
            self.assertEqual(scripts.bodies[2:], [(SOURCES / name).read_text() for name in names])
            self.assertIn('window.__DIORAMA_LAYERS__="";', scripts.bodies[1])

    def test_embedded_json_round_trips_unicode_and_script_endings(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rooms, layers = root / "rooms.json", root / "层.ini"
            data = {"rooms": [{"name": "</ScRiPt><script>oops</script>"}], "blobs": []}
            text = '# セーブ </script> <!-- <script>\n[layers:01:00]\nbg1 = z:0.5\n'
            rooms.write_text(json.dumps(data))
            layers.write_text(text)
            scripts = Scripts(build_document(rooms, layers))
            self.assertEqual(len(scripts.bodies),
                             len(SCRIPT_SOURCE.findall((SOURCES / "editor.body.html").read_text())) + 2)
            program = ('const vm=require("node:vm");const context={window:{}};'
                       'vm.runInNewContext(JSON.parse(process.argv[1]),context);'
                       'process.stdout.write(JSON.stringify(context.window));')
            result = subprocess.check_output(
                ["node", "-e", program, json.dumps("\n".join(scripts.bodies[:2]))], text=True)
            self.assertEqual(json.loads(result), {
                "__ACTION_BG__": data, "__DIORAMA_LAYERS__": text,
                "__ACTION_LIGHT_RESPONSE__": {r["kind"]: {k: r.get(k, 1) for k in ("illumination", "intensity", "reach", "receivers")}
                    for r in json.loads((ROOT / "assets/effects/light-response.json").read_text())},
                "__DIORAMA_LAYERS_NAME__": layers.name,
                "__ACTION_EFFECTS__": "[effects]\nversion=1\n",
                "__ACTION_VIEW__": preview_settings(root / "settings.ini"),
                "__ACTION_PREVIEW_WASM__": None, "__ROOM_PREVIEW_WASM__": None,
                "__ROOM_PREVIEW_SHADERS__": [],
                "__ACTION_ACTORS__": json.loads((ROOT / "assets/effects/actor-families.json").read_text()),
            "__ACTION_EFFECT_PRESETS__": json.loads((ROOT / "assets/effects/stage-presets.json").read_text())})

    def test_wasm_is_embedded_without_network_or_external_loader(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            rooms, wasm = root / "rooms.json", root / "preview.wasm"
            rooms.write_text('{"rooms":[],"blobs":[]}')
            payload = b'\0asm\x01\0\0\0</script>'
            wasm.write_bytes(payload)
            scripts = Scripts(build_document(rooms, root / "absent.ini", wasm_path=wasm))
            encoded = base64.b64encode(payload).decode("ascii")
            self.assertIn('window.__ACTION_PREVIEW_WASM__=' + json.dumps(encoded), scripts.bodies[1])
            self.assertTrue(all(source is None for source in scripts.sources))

    def test_preview_preferences_use_selected_camera_baseline(self):
        with tempfile.TemporaryDirectory() as directory:
            settings = Path(directory) / "settings.ini"
            settings.write_text('extended_aspect = 16:10\npixel_aspect = Square pixels\n'
                                'diorama_camera_mode = Dynamic Cam\n'
                                'diorama_dyncam_baseline_distance_x100 = 325\n'
                                'diorama_dyncam_baseline_tilt_x_mrad = 0\n'
                                'diorama_dyncam_baseline_tilt_y_mrad = 25\n'
                                'diorama_distance_x100 = 550\ndiorama_tilt_x_mrad = 75\n')
            dynamic = preview_settings(settings)
            self.assertEqual(dynamic['distance'], 3.25)
            self.assertEqual(dynamic['pixelAspect'], 'square')
            self.assertEqual(dynamic['tiltX'], 0)
            self.assertEqual(dynamic['tiltY'], .025)
            self.assertTrue(dynamic['rimLight'])
            self.assertTrue(dynamic['environmentalEffects'])
            self.assertNotIn('finalBattle', dynamic)
            settings.write_text(settings.read_text().replace('Dynamic Cam', 'Free Cam'))
            free = preview_settings(settings)
            self.assertEqual(free['distance'], 5.5)
            self.assertEqual(free['tiltX'], .075)
            self.assertEqual(free['cameraMode'], 'free')
            settings.write_text(settings.read_text() + 'pixel_aspect = 4:3 CRT\nextended_aspect = off\n')
            self.assertEqual(preview_settings(settings)['pixelAspect'], 'crt')
            self.assertEqual(preview_settings(settings)['aspect'], '4:3')
            settings.write_text(settings.read_text() + 'gpu_fx_rim = Off\n')
            self.assertFalse(preview_settings(settings)['rimLight'])
            settings.write_text(settings.read_text() + 'death_heim_final_battle = On\n')
            settings.write_text(settings.read_text() + 'action_environmental_effects = Off\n')
            self.assertFalse(preview_settings(settings)['environmentalEffects'])
            self.assertNotIn('finalBattle', preview_settings(settings))
            for mode, expected in [('Plane', 0), ('Skybox', 1), ('Plane + skybox', 2),
                                   ('Off', 0), ('Skybox only', 1)]:
                settings.write_text(f'diorama_skybox = {mode}\ndiorama_layer_backdrop = Off\n')
                view = preview_settings(settings)
                self.assertEqual(view['skybox'], expected)
                self.assertNotIn('showBackdrop', view)
            for aspect in ('Auto', 'Stretch'):
                settings.write_text('extended_aspect = '+aspect+'\n'
                                    'diorama_camera_mode = Dynamic Cam\n'
                                    'diorama_dyncam_baseline_distance_x100 = 0\n'
                                    'diorama_vertical_extend = 32\n'
                                    'diorama_skybox = Both\n')
                view = preview_settings(settings)
                self.assertEqual(view['aspect'], aspect)
                self.assertEqual(view['distance'], 0)
                self.assertEqual(view['vertical'], 32)
                self.assertEqual(view['skybox'], 2)


if __name__ == "__main__":
    unittest.main()
