#pragma once

#include "IXCAFDocProcessor.hxx"
#include "XCAFDocProcessor.hxx"
#include "XCAFSTEPProcessor.hxx"
#include "XCAFIGESProcessor.hxx"
#include "XCAFBREPProcessor.hxx"
#include "XCAFVRMLProcessor.hxx"
#include <memory>
#include <string>
#include <algorithm>


class XCAFDocProcessorFactory
{
public:
    // The processor works through `converter` (the loader's own); the converter has to outlive it.
    static std::unique_ptr<IXCAFDocProcessor> createProcessor(const std::string& extension, BRepToAssimpConverter& converter);

private:
    static std::string toLowerCase(const std::string& str);
};

