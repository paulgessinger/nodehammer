# Font Awesome for the viewer

The viewer uses `FontAwesome::FontAwesome` for two headers. Conan downloads
`IconsFontAwesome7.h` from IconFontCppHeaders and generates `fa-solid-900.h`
from the Free Solid desktop OTF. The ImGui recipe builds
`binary_to_compressed_c` for the build machine, including when the viewer
targets WebAssembly. The font stays embedded in the viewer.

To update Font Awesome, pin the desktop archive and the matching icon header
and license in [conandata.yml](conandata.yml). Verify all three SHA-256 hashes
and update the viewer requirement in [conanfile.py](../../conanfile.py)
and the recipe exports in [Justfile](../../Justfile),
[ci/build.sh](../../ci/build.sh) and
[ci/update-conan-lock.py](../../ci/update-conan-lock.py).
When updating ImGui, keep the tool requirement here in sync with the viewer.
Run `python ci/update-conan-lock.py` from the repository root, then
`just deps`, `just configure` and `just build`.

The package includes the SIL Open Font License for the font and the Zlib
license for the icon header. Both are included in the viewer's third-party
notices.
