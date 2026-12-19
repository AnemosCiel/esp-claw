idf_component_register(SRCS "s31_json.c"
                       INCLUDE_DIRS "include"
                       REQUIRES espressif__cjson
                       PRIV_REQUIRES pthread)
