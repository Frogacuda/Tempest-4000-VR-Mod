# Signing the existing v1.0.1 release

Apply with the repository URL and its [code signing policy](../../README.md#code-signing-policy). The build workflow can run while the application is under review. [SignPath Foundation application](https://signpath.org/apply)

After enrollment, link the project to the SignPath GitHub trusted build system and grant the SignPath GitHub App access to this repository. Configure the project's default artifact configuration using [artifact-configuration.xml](artifact-configuration.xml). Assign the maintainer release approval rights and give the workflow's API token submitter rights. [SignPath GitHub setup](https://docs.signpath.io/trusted-build-systems/github)

In GitHub, put the submitter token in the **signpath** environment secret `SIGNPATH_API_TOKEN`. Set the environment variables `SIGNPATH_ORGANIZATION_ID`, `SIGNPATH_PROJECT_SLUG`, and `SIGNPATH_SIGNING_POLICY_SLUG` to the values issued by SignPath. Set the **repository variable** `SIGNPATH_SIGNER_SUBJECT` to the full Windows certificate subject confirmed through the enrolled project. The publication job uses it to verify the publisher independently of the signing job.

Run **Build and sign the v1.0.1 installer** from `main` and select the signing option. Download the unsigned installer from that run for the playtest before approving the signing request in SignPath. Each run compiles the native bridge and the installer anew. Once approved, GitHub checks the signed copy against the unsigned artifact from the same run and replaces the installer and checksum on the existing release.

The workflow checks the game and launcher source against the published v1.0.1 commit and the generated patch against the released delta. It preserves the tagged source ZIP. Temporary release assets named `pending-*` and `original-*` hold verified uploads and the previous downloads during the replacement. If GitHub interrupts publication, rerun the publication job for the same signed artifact.
