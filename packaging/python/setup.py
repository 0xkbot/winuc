"""The ctypes binding has no Python ABI dependency; its DLL targets Windows."""
from setuptools import setup
from setuptools.command.bdist_wheel import bdist_wheel


class WindowsWheel(bdist_wheel):
    # 功能：完成标准构建选项处理，并把包含 Windows DLL 的 wheel 标为平台专用。
    # 参数 self：正在初始化构建选项的 wheel 命令对象。
    def finalize_options(self):
        super().finalize_options()
        self.root_is_pure = False

    # 功能：为 Windows wheel 标注 Python 3 适用且无 Python ABI 依赖。
    # 参数 self：提供目标平台名的 wheel 命令对象。
    # 返回：由 Python 版本、ABI 和平台组成的标记元组。
    def get_tag(self):
        return "py3", "none", self.plat_name


setup(cmdclass={"bdist_wheel": WindowsWheel})
