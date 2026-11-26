#pragma once
#include <string>
#include <vector>

#include "event.h"
#include "rules.h"
#include "tmpl.h"

std::string to_json(const std::string& file, const Template& t, const Detections& d,
                    const std::vector<ItemResult>& items, const std::vector<Section>& sections = {});
