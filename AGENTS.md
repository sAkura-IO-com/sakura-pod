# 改配置不要修改sdkconfig、sdkconfig.old，因为这两个不方便git管理，请修改sdkconfig.defaults

# 每次改了sdkconfig.defaults后需要重新配置项目：
rm -f sdkconfig sdkconfig.old
idf.py reconfigure

# 若使用idf.py menuconfig修改了配置：
记得运行idf.py save-defconfig