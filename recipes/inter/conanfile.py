import os

from conan import ConanFile
from conan.tools.files import copy, get


class InterConan(ConanFile):
    name = "inter"
    description = "Inter typefaces for the nodehammer viewer"
    homepage = "https://rsms.me/inter/"
    license = "OFL-1.1"
    package_type = "header-library"

    def build_requirements(self):
        self.tool_requires(
            "imgui/1.93.1",
            options={"font_compressor_only": True},
            package_id_mode="recipe_revision_mode",
        )

    def source(self):
        get(self, **self.conan_data["sources"][str(self.version)])

    def build(self):
        for weight in ("Regular", "SemiBold"):
            self.run(
                f'binary_to_compressed_c -u8 "extras/ttf/Inter-{weight}.ttf" '
                f'inter_{weight.lower()} > inter-{weight.lower()}.h'
            )

    def package(self):
        copy(self, "inter-*.h", self.build_folder, os.path.join(self.package_folder, "include"))
        copy(self, "LICENSE.txt", self.source_folder, os.path.join(self.package_folder, "licenses"))

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "inter")
        self.cpp_info.set_property("cmake_target_name", "Inter::Inter")
        self.cpp_info.libdirs = []
        self.cpp_info.bindirs = []
