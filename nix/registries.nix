{ fetchFromGitHub }:
{
  central = fetchFromGitHub {
    owner = "bazelbuild";
    repo = "bazel-central-registry";
    rev = "b3e48ed4e84dd641ef337e9aab274e1b627725fb";
    hash = "sha256-hGfzWslzxMrhG7Bu+pMa8/I6HNpzNHG77jQpcbzNAes=";
  };
  clice = fetchFromGitHub {
    owner = "clice-io";
    repo = "bazel";
    rev = "ae6ff2cb5339acd3d6ad00072a7ddb0933c6ab6d";
    hash = "sha256-6giFGVjWrt/+N6iO0sfTa1acWTgCWdwXfT+zmf+AT7Q=";
  };
}
