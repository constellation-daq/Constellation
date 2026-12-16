# SPDX-FileCopyrightText: 2024 DESY and the Constellation authors
# SPDX-License-Identifier: EUPL-1.2

"""
Copy Satellite READMEs to documentation and convert them for MyST consumption
"""

import base64
import pathlib
import re
import urllib.request

import sphinx.util.logging
import yaml
from github.Repository import Repository
from gitlab.v4.objects.projects import Project
from slugify import slugify

logger = sphinx.util.logging.getLogger(__name__)


def add_markdown_metadata() -> str:
    return "---\nhtml_theme.show_nav_level: 0\n---\n"


def guess_language(path: pathlib.Path) -> str:
    """
    Guess the language of the satellite implementation based on the path they have been found in
    """
    if "cxx" in path.as_posix():
        return "C++"
    if "python" in path.as_posix():
        return "Python"
    return "Unknown"


def find_satellite_header(language: str, directory: pathlib.Path) -> tuple[pathlib.Path, str] | None:
    """
    Find the header file of a satellite in the specified directory and the class name / satellite type.
    For C++, this assumes the `TypeSatellite.hpp` naming scheme.
    For Python, this assumes the `from .XXX import Type` in `__main__` scheme.
    """
    if language == "C++":
        for file in directory.glob("*Satellite.hpp"):
            # Return the first matching file (assuming only one matches)
            return file, file.name.removesuffix(".hpp")
    elif language == "Python":
        main_py_file = directory / "__main__.py"
        if main_py_file.exists():
            with open(main_py_file) as file:
                content = file.read()
                # Search for an import statement that imports the desired class  (e.g. `from .Mariner import Mariner`)
                match = re.search(r"from\s+\.(\w+)\s+import\s+(\w+)", content)
                if match:
                    # Extract the module and satellite type from the import statement
                    py_file = directory / f"{match.group(1)}.py"
                    satellite_type = match.group(2)
                    if py_file.exists():
                        return py_file, satellite_type
    return None


def extract_parent_classes(language: str, satellite_header: pathlib.Path, satellite_type: str) -> list[str] | None:
    """
    Extract the parent classes from the C++ header file or Python __main__ file
    """
    with open(satellite_header) as file:
        content = file.read()
        if language == "C++":
            # Regular expression to find the parent class in C++ inheritance declaration
            match = re.search(rf"class\s+{satellite_type}\s*(?:final)?\s*:\s*public\s+((?:\w+::)*(\w*Satellite))\b", content)
            if match:
                return [match.group(2)]
        elif language == "Python":
            # Regex to match Python class inheritance (might be multiple)
            match = re.search(rf"class\s+{satellite_type}\s*\((.+)\):", content)
            if match:
                # split multiple classes, remove whitespaces
                return match.group(1).replace(" ", "").split(",")
    return None


def extract_front_matter(markdown: str, fallback_title: str) -> tuple[str, str, str, list[str]]:
    """
    Extract title, category, language and parent classes from a YAML front-matter in Markdown
    """
    category = "Uncategorized"
    language = "Unknown"
    parent_classes = []
    title = fallback_title

    yaml_match = re.match(r"^---\n(.+?)\n---\n", markdown, flags=re.DOTALL)
    if yaml_match:
        raw_yaml = yaml_match.group(1)
        yaml_data = yaml.safe_load(raw_yaml)
        if "title" in yaml_data.keys():
            title = str(yaml_data["title"])
        if "category" in yaml_data.keys():
            category = str(yaml_data["category"])
        if "language" in yaml_data.keys():
            language = str(yaml_data["language"])
        if "parent_class" in yaml_data.keys():
            parent_classes = [str(yaml_data["parent_class"])]

    return title, category, language, parent_classes


def convert_front_matter(markdown: str, extra_front_matter: dict[str, str]):
    """
    Converts YAML front-matter in a string from Markdown to plain text in Markdown
    """
    yaml_match = re.match(r"^---\n(.+?)\n---\n", markdown, flags=re.DOTALL)
    if yaml_match:
        raw_yaml = yaml_match.group(1)
        yaml_data = yaml.safe_load(raw_yaml)
        yaml_endpos = yaml_match.end(0)
        string_after_yaml = markdown[yaml_endpos:]

        # Add title
        converted_front_matter = add_markdown_metadata() + "# " + yaml_data["title"] + " Satellite\n\n"

        # Build header table
        converted_front_matter += "| Name | " + yaml_data["title"] + " |\n"
        converted_front_matter += "| ---- | ---- |\n"
        skipped_keys = ["title", "parent_class"]
        for key, value in yaml_data.items():
            if key in skipped_keys:
                continue
            converted_front_matter += "| " + key.capitalize() + " | " + value + " |\n"
        for key, value in extra_front_matter.items():
            converted_front_matter += "| " + key.capitalize() + " | " + value + " |\n"

        # Return new Markdown
        return converted_front_matter + string_after_yaml

    # No YAML data found, throw exception
    raise Exception("No YAML data found")


def language_shortcode(language: str) -> str:
    """
    Return the language shortcode used for parent class templates
    """
    if language == "C++":
        return "cxx"
    if language == "Python":
        return "py"
    return language


def append_parent_classes(language: str, parent_classes: list[str]) -> str:
    """
    Append parent classes to the README.md file based on the parent class.
    """
    # List of classes whose content should be appended in order
    if any(
        class_name in ["ReceiverSatellite", "TransmitterSatellite", "DataReceiver", "DataSender"]
        for class_name in parent_classes
    ):
        parent_classes.append("Satellite")

    append = ""

    # Append parameter content for each relevant class
    append += "\n```{include} _parameter_header.md\n```\n"
    for class_name in parent_classes:
        logger.verbose(f"Appending parameters for parent classes: {parent_classes}")
        content_file = "_parameters_" + language_shortcode(language) + "_" + class_name + ".md"
        if content_file and (pathlib.Path("satellites") / content_file).exists():
            append += "\n```{include} " + content_file + "\n```\n"
        else:
            logger.verbose(f"Could not find parent class file {content_file}")

    # Append metric content for each relevant class
    append += "\n```{include} _metric_header.md\n```\n"
    for class_name in parent_classes:
        logger.verbose(f"Appending parameters for parent classes: {parent_classes}")
        content_file = "_metrics_" + language_shortcode(language) + "_" + class_name + ".md"
        if content_file and (pathlib.Path("satellites") / content_file).exists():
            append += "\n```{include} " + content_file + "\n```\n"
        else:
            logger.verbose(f"Could not find parent class file {content_file}")

    return append


def convert_satellite_readme(
    markdown: str, language: str, parent_classes: list[str], extra_front_matter: dict[str, str] | None = None
) -> str:
    """
    Convert Markdown front-matter and append parent classes
    """
    if extra_front_matter is None:
        extra_front_matter = {}

    # Convert front matter
    markdown = convert_front_matter(markdown, extra_front_matter)

    # Append parent classes
    if parent_classes:
        markdown += append_parent_classes(language, parent_classes)

    return markdown


def convert_satellite_readme_repo(in_path: pathlib.Path, out_path: pathlib.Path) -> tuple[str, str, str]:
    """
    Converts a satellite README in the repo. The output is written to `<out_path>/<satellite_type>.md`.
    Returns the satellite title, type and category.
    """
    # Read file contents
    with in_path.open(mode="r", encoding="utf-8") as in_file:
        markdown = in_file.read()

    # Extract title and category (language and parent classes are not defined in repo READMEs)
    title, category, language, parent_classes = extract_front_matter(markdown, in_path.parent.name)

    # Extract language
    language = guess_language(in_path)

    # Find parent classes
    header_result = find_satellite_header(language, in_path.parent)
    if header_result:
        satellite_header, satellite_type = header_result
        logger.verbose(f"Satellite definition file for {satellite_type}: {satellite_header}")
        parent_classes = extract_parent_classes(language, satellite_header, satellite_type)
        if parent_classes:
            logger.verbose(f"Appending parent classes: {parent_classes}")
        else:
            logger.warning(f"No parent classes for {satellite_type} found in {satellite_header}")
            parent_classes = []
    else:
        logger.warning(f"No satellite definition found in {in_path.parent}")

    # Convert markdown
    markdown = convert_satellite_readme(markdown, language, parent_classes, {"Language": language})

    # Write file
    (out_path / slugify(in_path.parent.name, lowercase=False)).with_suffix(".md").write_text(markdown)

    # Return satellite title, type and category
    return title, in_path.parent.name, category


def convert_satellite_readme_ext(
    satellite_type: str, readme_url: str, website: str, out_path: pathlib.Path
) -> tuple[str, str] | None:
    """
    Converts and copies an external satellite README. The output is written to `<out_path>/<satellite_type>.md`.
    Returns the title and category (if external satellite readme can be converted, else None).
    """
    # Run everything in try-except in case no internet connection or other error
    try:
        # Download README
        request = urllib.request.urlopen(readme_url)
        markdown = request.read().decode()

        # Extract title, category, language and parent classes
        title, category, language, parent_classes = extract_front_matter(markdown, satellite_type)

        # Convert markdown
        markdown = convert_satellite_readme(markdown, language, parent_classes, {"Website": f"[{website}]({website})"})

        # Write Markdown
        (out_path / slugify(satellite_type, lowercase=False)).with_suffix(".md").write_text(markdown)

        # Return title and category
        return title, category

    except Exception as e:
        logger.warning(f"Failed to convert external satellite README for {satellite_type}: {str(e)}")
    return None


def convert_satellite_readme_gitlab(
    satellite_type: str, readme: str, website: str, project: Project, out_path: pathlib.Path
) -> tuple[str, str] | None:
    """
    Converts and copies a satellite README from a GitLab project. The output is written to `<out_path>/<satellite_type>.md`.
    Returns the title and category (if satellite readme can be converted, else None).
    """
    # Run everything in try-except in case no internet connection or other error
    try:
        # Check if this project has a tag, if not, skip
        tags = project.tags.list(order_by="updated", sort="desc")
        if not tags:
            logger.info(f"Skipping {satellite_type} because repository does not provide any tag")
            return None

        # Download README for the latest tag:
        markdown = project.files.raw(file_path=readme, ref=tags[0].name).decode()

        # Extract title, category, language and parent classes
        title, category, language, parent_classes = extract_front_matter(markdown, satellite_type)

        # Convert markdown
        markdown = convert_satellite_readme(
            markdown, language, parent_classes, {"Website": f"[{website}]({website})", "Version": f"{tags[0].name}"}
        )

        # Write Markdown
        (out_path / slugify(satellite_type, lowercase=False)).with_suffix(".md").write_text(markdown)

        # Return title and category
        return title, category

    except Exception as e:
        logger.warning(f"Failed to convert external satellite README for {satellite_type}: {str(e)}")
    return None


def convert_satellite_readme_github(
    satellite_type: str, readme: str, website: str, repository: Repository, out_path: pathlib.Path
) -> tuple[str, str] | None:
    """
    Converts and copies a satellite README from a GitHub project. The output is written to `<out_path>/<satellite_type>.md`.
    Returns the title and category (if satellite readme can be converted, else None).
    """
    # Run everything in try-except in case no internet connection or other error
    try:
        # Check if this project has a tag, if not, skip
        tag = next(iter(repository.get_tags()), None)
        if not tag:
            logger.info(f"Skipping {satellite_type} because repository does not provide any tag")
            return None

        # Download README for the latest tag:
        markdown = base64.b64decode(repository.get_contents(path=readme, ref=tag.name).content).decode()

        # Extract title, category, language and parent classes
        title, category, language, parent_classes = extract_front_matter(markdown, satellite_type)

        # Convert markdown
        markdown = convert_satellite_readme(
            markdown, language, parent_classes, {"Website": f"[{website}]({website})", "Version": f"{tag.name}"}
        )

        # Write Markdown
        (out_path / slugify(satellite_type, lowercase=False)).with_suffix(".md").write_text(markdown)

        # Return title and category
        return title, category

    except Exception as e:
        logger.warning(f"Failed to convert external satellite README for {satellite_type}: {str(e)}")
    return None
