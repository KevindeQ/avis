class ConfigurationError(RuntimeError):
    """
    Raised when an error is encountered in the configuration
    """


class FontAtlasError(RuntimeError):
    """
    Raised when a font can't be baked into a label atlas
    """


class ShaderManifestError(RuntimeError):
    """
    Raised when a shader list, a reflection file or a shader's bindings can't be turned into a manifest
    """


class TimestampError(RuntimeError):
    """
    Raised when a timestamp or a timestamps file can't be parsed, or doesn't match the data it belongs to
    """


class UnknownFormat(RuntimeError):
    """
    Raised when an unknown input or output format is encountered
    """


class PackFormatError(RuntimeError):
    """
    Raised when a pack file, a blob file, a payload or a sequence pack's manifest doesn't follow its format
    """


class HashFileError(RuntimeError):
    """
    Raised when a --record-hashes file can't be read, or two runs' hash files can't be paired
    """
