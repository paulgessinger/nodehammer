import os

from conan import ConanFile
from conan.tools.files import copy, download, get


class FontAwesomeConan(ConanFile):
    name = "fontawesome"
    description = "Font Awesome Free Solid and icon names for Dear ImGui"
    homepage = "https://fontawesome.com/"
    license = "OFL-1.1 AND Zlib"
    package_type = "header-library"

    def build_requirements(self):
        # Run ImGui's compressor on the build machine, even for Emscripten.
        self.tool_requires(
            "imgui/1.93.1",
            options={"font_compressor_only": True},
            package_id_mode="recipe_revision_mode",
        )

    def source(self):
        sources = self.conan_data["sources"][str(self.version)]
        get(self, **sources["font"], strip_root=True, excludes=["*/metadata/*", "*/svgs*"])
        download(self, **sources["icons"], filename="IconsFontAwesome7.h")
        download(self, **sources["icons_license"], filename="IconFontCppHeaders-LICENSE.txt")

    def build(self):
        self.run(
            'binary_to_compressed_c -u8 "otfs/Font Awesome 7 Free-Solid-900.otf" '
            'fa_solid_900 > fa-solid-900.h'
        )

    def package(self):
        include = os.path.join(self.package_folder, "include")
        copy(self, "IconsFontAwesome7.h", self.source_folder, include)
        copy(self, "fa-solid-900.h", self.build_folder, include)
        copy(self, "*LICENSE.txt", self.source_folder, os.path.join(self.package_folder, "licenses"))

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "fontawesome")
        self.cpp_info.set_property("cmake_target_name", "FontAwesome::FontAwesome")
        self.cpp_info.libdirs = []
        self.cpp_info.bindirs = []
