/* SPDX-License-Identifier: Apache-2.0
 *
 * High-speed A/B ROM flash for OrangeFox (AERA otaripper pipeline).
 */
#pragma once
#include <string>
#include <ziparchive/zip_archive.h>

enum class HighSpeedResult {
	kNotApplicable,  // toggle off, ADB sideload, or not an A/B payload zip: run the normal path
	kAborted,        // the toggle was on and something went wrong: stop, never fall back
	kSucceeded,
};

HighSpeedResult TryHighSpeedAbInstall(const std::string& package, ZipArchiveHandle zip);
