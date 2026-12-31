/**
 * @file drivers/include/drv/pinctrl/pinconf.h
 * @brief 中文简要说明
 */
#ifndef __PINCTRL_PINCONF_H__
#define __PINCTRL_PINCONF_H__

#ifdef CONFIG_PINCONF

#include <drv/pinctrl/machine.h>
#include <vmm_char_device.h>

struct pinctrl_device;
typedef struct pinctrl_device pinctrl_device_t;
struct vmm_char_device;

/**
 * struct pinconf_ops - pin config operations, to be implemented by
 * pin configuration capable drivers.
 * @is_generic: for pin controllers that want to use the generic interface,
 *  this flag tells the framework that it's generic.
 * @pin_config_get: get the config of a certain pin, if the requested config
 *  is not available on this controller this should return -ENOTSUPP
 *  and if it is available but disabled it should return -EINVAL
 * @pin_config_set: configure an individual pin
 * @pin_config_group_get: get configurations for an entire pin group
 * @pin_config_group_set: configure all pins in a group
 * @pin_config_dbg_parse_modify: optional debugfs to modify a pin configuration
 * @pin_config_dbg_show: optional debugfs display hook that will provide
 *  per-device info for a certain pin in debugfs
 * @pin_config_group_dbg_show: optional debugfs display hook that will provide
 *  per-device info for a certain group in debugfs
 * @pin_config_config_dbg_show: optional debugfs display hook that will decode
 *  and display a driver's pin configuration parameter
 */
struct pinconf_ops {
#ifdef CONFIG_GENERIC_PINCONF
    bool is_generic;
#endif
    int (*pin_config_get)(pinctrl_device_t *pctldev, unsigned pin, uint64_t *config);
    int (*pin_config_set)(pinctrl_device_t *pctldev, unsigned pin, uint64_t *configs, unsigned num_configs);
    int (*pin_config_group_get)(pinctrl_device_t *pctldev, unsigned selector, uint64_t *config);
    int (*pin_config_group_set)(pinctrl_device_t *pctldev, unsigned selector, uint64_t *configs, unsigned num_configs);
    int (*pin_config_dbg_parse_modify)(pinctrl_device_t *pctldev, const char *arg, uint64_t *config);
    void (*pin_config_dbg_show)(pinctrl_device_t *pctldev, vmm_char_device_t *s, unsigned offset);
    void (*pin_config_group_dbg_show)(pinctrl_device_t *pctldev, vmm_char_device_t *s, unsigned selector);
    void (*pin_config_config_dbg_show)(pinctrl_device_t *pctldev, vmm_char_device_t *s, uint64_t config);
};

#endif

#endif /* __PINCTRL_PINCONF_H__ */
