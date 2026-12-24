# 只依赖 mbedtls（零外部组件，构建不需要组件管理器网络）
idf_component_register(SRCS "main.c" REQUIRES mbedtls)
