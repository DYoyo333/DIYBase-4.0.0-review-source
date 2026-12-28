"""Compile independently without changing the 1.x library or its output."""
import importlib.util, os
from types import SimpleNamespace
from pathlib import Path

here=Path(__file__).resolve().parent
spec=importlib.util.spec_from_file_location('toolchain',here.parents[1]/'Runtime/Native/build.py')
toolchain=importlib.util.module_from_spec(spec)
spec.loader.exec_module(toolchain)
toolchain.ROOT=here
run=toolchain.subprocess.run
def compile_dll(command,**kwargs):
    if Path(command[0]).name.lower() in ('gcc','gcc.exe'):
        prefix=os.environ.get('DIY_GCC_BIN')
        command=[command[0],*(['-B'+prefix+'/'] if prefix else []),'-static-libgcc',*command[4:]]
    return run([*command,*['-I', 'C:\\Users\\Admin\\Desktop\\StateOfDecay2\\DIY Base\\Phase81\\vendor\\minhook\\include', 'C:\\Users\\Admin\\Desktop\\StateOfDecay2\\DIY Base\\Phase81\\vendor\\minhook\\src\\buffer.c', 'C:\\Users\\Admin\\Desktop\\StateOfDecay2\\DIY Base\\Phase81\\vendor\\minhook\\src\\hook.c', 'C:\\Users\\Admin\\Desktop\\StateOfDecay2\\DIY Base\\Phase81\\vendor\\minhook\\src\\trampoline.c', 'C:\\Users\\Admin\\Desktop\\StateOfDecay2\\DIY Base\\Phase81\\vendor\\minhook\\src\\hde\\hde64.c'],'-luser32','-lbcrypt'],**kwargs)
toolchain.subprocess=SimpleNamespace(run=compile_dll)
if __name__=='__main__': toolchain.main()
