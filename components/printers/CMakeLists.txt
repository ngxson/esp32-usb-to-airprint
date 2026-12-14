# Printer drivers (printer_driver.h): one source file per printer family.
idf_component_register(SRCS "printers.c" "canon_pixma.c" "tp_label.c" "brother_hbp.c" "brother_laser.c"
                            "hp_pcl3gui.c" "hp_deskjet.c"
                       INCLUDE_DIRS "include"
                       REQUIRES airprint canon_bjl)
