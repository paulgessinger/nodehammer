from conan import ConanFile
from conan.tools.build import check_min_cppstd
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import copy, get
import os


class ImGuiConan(ConanFile):
    name = "imgui"
    description = "Bloat-free graphical user interface library for C++."
    license = "MIT"
    homepage = "https://github.com/ocornut/imgui"
    url = "https://github.com/ocornut/imgui"
    topics = ("gui", "imgui", "dear-imgui")

    package_type = "library"
    settings = "os", "arch", "compiler", "build_type"
    options = {
        "shared": [True, False],
        "fPIC": [True, False],
        "font_compressor_only": [True, False],
    }
    default_options = {"shared": False, "fPIC": True, "font_compressor_only": False}
    implements = ["auto_shared_fpic"]
    exports_sources = "CMakeLists.txt"

    def layout(self):
        cmake_layout(self, src_folder="src")

    def configure(self):
        if self.options.font_compressor_only:
            self.package_type = "application"
            self.options.rm_safe("shared")
            self.options.rm_safe("fPIC")
        elif self.options.shared:
            self.options.rm_safe("fPIC")

    def source(self):
        get(self, **self.conan_data["sources"][str(self.version)], strip_root=True)
        copy(self, "CMakeLists.txt", self.export_sources_folder, self.source_folder)

    def validate(self):
        check_min_cppstd(self, 11)

    def generate(self):
        tc = CMakeToolchain(self)
        tc.variables["IMGUI_FONT_COMPRESSOR_ONLY"] = bool(self.options.font_compressor_only)
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        copy(self, "LICENSE.txt", self.source_folder, os.path.join(self.package_folder, "licenses"))
        cmake = CMake(self)
        cmake.install()

    def package_info(self):
        if self.options.font_compressor_only:
            self.cpp_info.includedirs = []
            self.cpp_info.libdirs = []
            return
        self.cpp_info.set_property("cmake_file_name", "imgui")
        self.cpp_info.set_property("cmake_target_name", "ImGui::ImGui")
        self.cpp_info.libs = ["imgui"]
