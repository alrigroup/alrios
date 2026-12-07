/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef ALRIOS_ARSIGN_ARAPP_SIGN_H
#define ALRIOS_ARSIGN_ARAPP_SIGN_H

#ifdef __cplusplus
extern "C" {
#endif

int arsign_cmd_sign_arapp(int argc, char **argv);
int arsign_cmd_verify_arapp_chain(int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif /* ALRIOS_ARSIGN_ARAPP_SIGN_H */
