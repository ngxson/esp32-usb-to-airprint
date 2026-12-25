# Printer drivers (printer_driver.h): one source file per printer family.
idf_component_register(SRCS "printers.c" "canon_pixma.c" "canon_ufr2.c" "tp_label.c" "brother_hbp.c" "brother_laser.c"
                            "hp_pcl3gui.c" "hp_deskjet.c" "epson_et2400.c"
                            "kyocera_kpsl.c" "jbig/jbig.c" "jbig/jbig_ar.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "jbig"
                       REQUIRES airprint canon_bjl)
