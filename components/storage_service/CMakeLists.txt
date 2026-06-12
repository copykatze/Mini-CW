idf_component_register(
    SRCS "storage_service.c"
    INCLUDE_DIRS "include"
    REQUIRES
        cw_trainer_service
        keyer_service
    PRIV_REQUIRES
        log
        nvs_flash
    EMBED_TXTFILES
        "qsocalls.csv"
)
