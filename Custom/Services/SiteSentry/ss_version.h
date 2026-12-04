/**
 * @file ss_version.h
 * @brief SiteSentry fork: our release name, reported to the portal as health.fw_version.
 *
 * Releases are tagged us-v<CamThink version>-<n> (DESIGN.md "Firmware fork"). The portal treats
 * any fw_version starting "us-v" as fork firmware that understands reply commands, so this must
 * keep that prefix. Bump the last number for every build loaded on a camera, and tag the commit.
 */
#ifndef SS_VERSION_H
#define SS_VERSION_H

#define SITESENTRY_FW_VERSION "us-v4.3.1-21"

#endif /* SS_VERSION_H */
