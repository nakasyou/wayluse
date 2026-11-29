#ifndef ATSPI_BUS_H
#define ATSPI_BUS_H

/* Well-known AT-SPI D-Bus names, paths, and interfaces.
 * Foundation constants for the future D-Bus implementation.
 * No D-Bus connection is opened by this package yet.
 * See https://gitlab.gnome.org/GNOME/at-spi2-core */

#define ATSPI_BUS_NAME "org.a11y.Bus"
#define ATSPI_BUS_PATH "/org/a11y/bus"
#define ATSPI_BUS_IFACE "org.a11y.Bus"
#define ATSPI_REGISTRY_BUS_NAME "org.a11y.atspi.Registry"
#define ATSPI_ROOT_PATH "/org/a11y/atspi/accessible/root"
#define ATSPI_NULL_PATH "/org/a11y/atspi/null"
#define ATSPI_REGISTRY_PATH "/org/a11y/atspi/registry"

#define ATSPI_IFACE_ACCESSIBLE "org.a11y.atspi.Accessible"
#define ATSPI_IFACE_ACTION "org.a11y.atspi.Action"
#define ATSPI_IFACE_COMPONENT "org.a11y.atspi.Component"
#define ATSPI_IFACE_TEXT "org.a11y.atspi.Text"
#define ATSPI_IFACE_EDITABLE_TEXT "org.a11y.atspi.EditableText"
#define ATSPI_IFACE_VALUE "org.a11y.atspi.Value"
#define ATSPI_IFACE_SELECTION "org.a11y.atspi.Selection"
#define ATSPI_IFACE_REGISTRY "org.a11y.atspi.Registry"
#define ATSPI_IFACE_CACHE "org.a11y.atspi.Cache"

#define ATSPI_COORD_SCREEN 0u
#define ATSPI_COORD_WINDOW 1u
#define ATSPI_COORD_PARENT 2u

/* Session-bus address override used by AT-SPI clients. */
#define ATSPI_BUS_ADDRESS_ENV "AT_SPI_BUS_ADDRESS"

/* Explicitly configured bus address, or NULL when unset/empty.
 * The returned pointer refers to process environment memory. */
const char *atspi_bus_address(void);

#endif
