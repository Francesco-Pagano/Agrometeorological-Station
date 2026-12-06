Import("env")
import os
import shutil

def copy_firmware(source, target, env):
    src = str(target[0])
    dst_dir = os.path.join(env.subst("$PROJECT_DIR"), "ota")
    os.makedirs(dst_dir, exist_ok=True)
    dst = os.path.join(dst_dir, "YOUR_FIRMWARE_NAME.bin")
    shutil.copy(src, dst)

env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", copy_firmware)
